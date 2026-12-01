/*
 * \brief  EGL back end of Mesa 26 for the panfrost driver (Mali CSF, panthor)
 * \author Ivan Loskutov
 * \date   2026-10-08
 *
 * Counterpart of repos/libports/src/lib/mesa/lima/platform_lima.c, written
 * for Mesa 26. The driver renders into a linear image ('back_image' of the
 * surface, created by the platform code); at swap, the image is mapped and
 * copied into the pixel buffer of the native window.
 *
 * A window of type FLIPPED ('Genode_egl_window_flipped') is rendered into
 * directly: its buffer (two frames, one above the other) is imported as
 * dma-buf ('genode_drm_import_dataspace') and each half becomes a linear
 * render target. The frame goes to the hidden half; at swap, the back end
 * waits for the GPU with a fence of the context, invalidates the CPU cache
 * for that half (the buffer is cached memory and the GPU is not coherent)
 * and calls the window's 'flip'. The imported buffer is never mapped by
 * Mesa: the GPU driver refuses CPU mappings of imported objects, and
 * implicit synchronization on it is a no-op (libdrm26's sync file of the
 * dma-buf is always signalled). A CPU read of a half (glReadPixels) is
 * served from the window buffer instead ('window_texture_map'). If the
 * buffer cannot be imported -- e.g.,
 * its 'stride' is no multiple of 64 bytes, which panfrost requires for
 * linear render targets -- the frame is rendered into 'back_image' and
 * copied into the hidden half.
 *
 * The device is reached through libdrm26 and its panthor back end. Its
 * descriptor is the constant 'Libdrm26::PANTHOR_FD'; Mesa learns the driver
 * from DRM_IOCTL_VERSION (name "panthor"), for which the pipe loader has the
 * panfrost driver.
 *
 * The back image is a linear render target. With cached buffer objects
 * its mapping is cached memory, and the
 * map for reading at swap -- 'dri2_map_image', i.e. the driver's
 * 'panfrost_ptr_map' -- waits for the GPU and then invalidates the CPU
 * cache for the mapped range. The copy must therefore go through that map
 * and never through a pointer kept from an earlier frame.
 */

/*
 * SPDX-License-Identifier: MIT
 */

/* Mesa */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <egl_dri2.h>
#include <egldevice.h>
#include <dri_util.h>
#include <drm-uapi/drm_fourcc.h>
#include <util/os_time.h>
#include <util/u_inlines.h>
#include <dri_screen.h>
#include <pipe/p_context.h>
#include <pipe/p_screen.h>

/* libc */
#include <errno.h>
#include <pthread.h>
#include <string.h>

/* local */
#include <genode_egl.h>
#include <libdrm26.h>
#include <libdrm26/genode_import.h>

enum { BYTES_PER_PIXEL = 4 };


/*
 * Where the time of a swap goes: with the environment variable
 * MESA26_SWAP_STATS set, one line per 256 frames with the mean time of
 * the flush (submit), of the mapping (wait for the GPU and, with a cached
 * back image, the cache invalidation) and of the copy into the window's
 * buffer. For a window rendered into directly, "map" is the wait for the
 * fence and the last column ('last') is the cache invalidation.
 */
static uint64_t swap_now_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec*1000000 + (uint64_t)ts.tv_nsec/1000;
}


static void swap_stats(uint64_t t0, uint64_t t1, uint64_t t2, uint64_t t3,
                       char const *last)
{
	static int      enabled = -1;
	static uint64_t flush_us, map_us, copy_us, last_us;
	static unsigned frames;

	if (enabled < 0)
		enabled = getenv("MESA26_SWAP_STATS") != NULL;
	if (!enabled)
		return;

	flush_us += t1 - t0; map_us += t2 - t1; copy_us += t3 - t2;

	if (++frames < 256)
		return;

	printf("swap stats: per frame %u us in total: flush %u us, map %u us, "
	       "%s %u us\n",
	       (unsigned)((t3 - last_us)/frames), (unsigned)(flush_us/frames),
	       (unsigned)(map_us/frames), last, (unsigned)(copy_us/frames));

	flush_us = map_us = copy_us = 0; frames = 0; last_us = t3;
}


/**
 * Clean and invalidate the data cache for a range, to the point of coherency
 *
 * Executed at EL0, which base-hw permits (SCTLR_EL1.UCI and UCT). 'dc civac'
 * acts on the physical line in all caches of the shareability domain, so
 * it also removes lines that another component (the GUI server) holds for
 * its own mapping of the buffer.
 */
static void cache_clean_invalidate(void *start, unsigned long size)
{
	uint64_t ctr;
	asm volatile ("mrs %0, ctr_el0" : "=r" (ctr));

	/* CTR_EL0.DminLine: log2 of the words of the smallest data cache line */
	unsigned long const line = 4UL << ((ctr >> 16) & 0xf);

	char       *p   = (char *)((uintptr_t)start & ~(line - 1));
	char const *end = (char const *)start + size;

	for (; p < end; p += line)
		asm volatile ("dc civac, %0" : : "r" (p) : "memory");

	asm volatile ("dsb sy" : : : "memory");
}


/**
 * Swap of a window that the GPU renders into directly
 */
static EGLBoolean swap_flipped(_EGLDisplay *disp,
                               struct dri2_egl_context *dri2_ctx,
                               struct dri2_genode_surface *genode_surf,
                               struct Genode_egl_window_flipped *window,
                               uint64_t t0)
{
	struct dri2_egl_display *dri2_dpy = dri2_egl_display(disp);

	uint64_t const t1 = swap_now_us();

	/*
	 * Fence of the context's last submission (the frame flushed by the
	 * caller): the export of the context's syncobj as sync file at
	 * creation is a snapshot of that job. Waiting on the buffer object
	 * itself would not wait -- the object is imported and its implicit
	 * fence is always signalled.
	 */
	void *fence = dri_create_fence(dri2_ctx->dri_context);
	if (!fence)
		return _eglError(EGL_BAD_ALLOC, "genode: no fence for the frame");

	bool const done = dri_client_wait_sync(dri2_ctx->dri_context, fence, 0,
	                                       OS_TIMEOUT_INFINITE);
	dri_destroy_fence(dri2_dpy->dri_screen_render_gpu, fence);

	if (!done)
		return _eglError(EGL_BAD_ALLOC, "genode: wait for the frame failed");

	uint64_t const t2 = swap_now_us();

	int const           half  = genode_surf->hidden;
	unsigned long const bytes = dri2_genode_half_bytes(window);

	cache_clean_invalidate(window->addr + half*bytes, bytes);

	uint64_t const t3 = swap_now_us();

	window->flip(window, half);
	genode_surf->hidden = !half;

	swap_stats(t0, t1, t2, t3, "invalidate");

	return EGL_TRUE;
}


static EGLBoolean panfrost_swap_buffers(_EGLDisplay *disp, _EGLSurface *draw)
{
	uint64_t const t0 = swap_now_us();
	struct dri2_genode_surface       *genode_surf = dri2_genode_surface(draw);
	struct dri2_egl_surface          *dri2_surf   = dri2_egl_surface(draw);
	struct Genode_egl_window         *window      = dri2_surf->g_win;
	struct Genode_egl_window_flipped *flipped     = dri2_genode_flipped(dri2_surf);
	struct dri2_egl_context          *dri2_ctx    = dri2_egl_context(_eglGetCurrentContext());

	/* submits the frame */
	dri2_flush_drawable_for_swapbuffers(disp, draw);

	/* the next frame asks for its render target ('image_get_buffers') */
	dri_invalidate_drawable(dri2_surf->dri_drawable);

	if (dri2_ctx && genode_surf->half[0])
		return swap_flipped(disp, dri2_ctx, genode_surf, flipped, t0);

	if (!dri2_ctx || !dri2_surf->back_image)
		return EGL_TRUE;

	uint64_t const t1 = swap_now_us();

	/*
	 * Mapping for reading waits until the GPU has finished the frame and
	 * invalidates the CPU cache for the image if its mapping is cached
	 */
	void *map_data = NULL;
	int   stride   = 0;
	char *pixels   = dri2_map_image(dri2_ctx->dri_context, dri2_surf->back_image,
	                                0, 0, dri2_surf->base.Width,
	                                dri2_surf->base.Height,
	                                __DRI_IMAGE_TRANSFER_READ, &stride, &map_data);
	if (!pixels)
		return EGL_TRUE;

	uint64_t const t2 = swap_now_us();

	int const dst_stride = dri2_genode_stride(dri2_surf);
	int const width      = MIN2(window->width,  dri2_surf->base.Width);
	int const height     = MIN2(window->height, dri2_surf->base.Height);

	/* a FLIPPED window gets the frame in its hidden half */
	char *dst = (char *)window->addr;
	if (flipped)
		dst += genode_surf->hidden*dri2_genode_half_bytes(flipped);

	dri2_genode_copy_rows(pixels, stride, dst, dst_stride,
	                      width*BYTES_PER_PIXEL, height);

	dri2_unmap_image(dri2_ctx->dri_context, dri2_surf->back_image, map_data);

	swap_stats(t0, t1, t2, swap_now_us(), "copy and unmap");

	if (flipped) {
		flipped->flip(flipped, genode_surf->hidden);
		genode_surf->hidden = !genode_surf->hidden;
	}

	return EGL_TRUE;
}


/*
 * CPU reads of the render targets in a window buffer (glReadPixels of the
 * window, Qt's 'grabWindow')
 *
 * The driver would map the imported buffer object, which the GPU driver
 * refuses, and its wait and cache maintenance do not cover imported
 * objects. The pipe contexts of the screen therefore get a 'texture_map'
 * that serves a read of such a target from the window buffer itself: it
 * flushes the context and waits for its last submission (the frame in the
 * target is complete), invalidates the CPU cache for the rows read and
 * returns a pointer into the half that is the target. The half is the one
 * the read asks for: the back buffer of the drawable is the resource of
 * the hidden half, as 'panfrost_image_get_buffers' handed it out. Maps for
 * writing, and maps of all other resources, go to the driver.
 */
enum { MAX_WINDOW_TARGETS = 16, MAX_WINDOW_TRANSFERS = 8 };

struct window_target
{
	struct pipe_resource *resource;
	unsigned char        *addr;    /* CPU address of the half */
	int                   stride;
};

static struct window_target  window_targets[MAX_WINDOW_TARGETS];
static struct pipe_transfer *window_transfers[MAX_WINDOW_TRANSFERS];
static pthread_mutex_t       window_targets_mutex = PTHREAD_MUTEX_INITIALIZER;

static struct pipe_context *(*driver_context_create)(struct pipe_screen *, void *, unsigned);
static void *(*driver_texture_map)(struct pipe_context *, struct pipe_resource *,
                                   unsigned, unsigned, const struct pipe_box *,
                                   struct pipe_transfer **);
static void (*driver_texture_unmap)(struct pipe_context *, struct pipe_transfer *);


static bool register_window_target(struct pipe_resource *resource,
                                   unsigned char *addr, int stride)
{
	bool done = false;

	pthread_mutex_lock(&window_targets_mutex);
	for (unsigned i = 0; i < MAX_WINDOW_TARGETS && !done; i++) {
		if (window_targets[i].resource)
			continue;
		window_targets[i] = (struct window_target) { resource, addr, stride };
		done = true;
	}
	pthread_mutex_unlock(&window_targets_mutex);

	if (!done)
		fprintf(stderr, "genode: too many window buffers, reads of one fail\n");
	return done;
}


static void unregister_window_target(struct pipe_resource *resource)
{
	pthread_mutex_lock(&window_targets_mutex);
	for (unsigned i = 0; i < MAX_WINDOW_TARGETS; i++)
		if (window_targets[i].resource == resource)
			window_targets[i] = (struct window_target) { NULL, NULL, 0 };
	pthread_mutex_unlock(&window_targets_mutex);
}


static bool find_window_target(struct pipe_resource *resource,
                               struct window_target *target)
{
	bool found = false;

	pthread_mutex_lock(&window_targets_mutex);
	for (unsigned i = 0; i < MAX_WINDOW_TARGETS && !found; i++) {
		if (window_targets[i].resource != resource)
			continue;
		*target = window_targets[i];
		found   = true;
	}
	pthread_mutex_unlock(&window_targets_mutex);

	return found;
}


/**
 * Add ('add' true) or remove a transfer of a window target
 *
 * \return true if done (a free slot, or the transfer was one of ours)
 */
static bool window_transfer(struct pipe_transfer *transfer, bool add)
{
	bool done = false;

	pthread_mutex_lock(&window_targets_mutex);
	for (unsigned i = 0; i < MAX_WINDOW_TRANSFERS && !done; i++) {
		if (window_transfers[i] != (add ? NULL : transfer))
			continue;
		window_transfers[i] = add ? transfer : NULL;
		done = true;
	}
	pthread_mutex_unlock(&window_targets_mutex);

	return done;
}


static void *window_texture_map(struct pipe_context *pctx,
                                struct pipe_resource *resource,
                                unsigned level, unsigned usage,
                                const struct pipe_box *box,
                                struct pipe_transfer **out_transfer)
{
	struct window_target target;

	if ((usage & PIPE_MAP_WRITE) || !find_window_target(resource, &target))
		return driver_texture_map(pctx, resource, level, usage, box, out_transfer);

	*out_transfer = NULL;

	struct pipe_transfer *transfer = calloc(1, sizeof *transfer);
	if (!transfer)
		return NULL;

	if (!window_transfer(transfer, true)) {
		free(transfer);
		return NULL;
	}

	/* the GPU has finished all work of the context, the frame included */
	struct pipe_screen       *screen = pctx->screen;
	struct pipe_fence_handle *fence  = NULL;

	pctx->flush(pctx, &fence, 0);
	if (fence) {
		screen->fence_finish(screen, pctx, fence, OS_TIMEOUT_INFINITE);
		screen->fence_reference(screen, &fence, NULL);
	}

	unsigned char *start = target.addr + (long)box->y*target.stride
	                                   + (long)box->x*BYTES_PER_PIXEL;

	/* lines left from before the GPU wrote the frame */
	if (box->width > 0 && box->height > 0)
		cache_clean_invalidate(start, (unsigned long)(box->height - 1)*target.stride
		                              + (unsigned long)box->width*BYTES_PER_PIXEL);

	pipe_resource_reference(&transfer->resource, resource);
	transfer->level        = level;
	transfer->usage        = usage;
	transfer->box          = *box;
	transfer->stride       = target.stride;
	transfer->layer_stride = (uintptr_t)target.stride*resource->height0;

	*out_transfer = transfer;
	return start;
}


static void window_texture_unmap(struct pipe_context *pctx,
                                 struct pipe_transfer *transfer)
{
	if (!window_transfer(transfer, false)) {
		driver_texture_unmap(pctx, transfer);
		return;
	}

	pipe_resource_reference(&transfer->resource, NULL);
	free(transfer);
}


static struct pipe_context *window_context_create(struct pipe_screen *screen,
                                                  void *priv, unsigned flags)
{
	struct pipe_context *pctx = driver_context_create(screen, priv, flags);
	if (!pctx)
		return NULL;

	if (!driver_texture_map) {
		driver_texture_map   = pctx->texture_map;
		driver_texture_unmap = pctx->texture_unmap;
	}

	/* all contexts of the driver share the functions */
	if (pctx->texture_map   != driver_texture_map
	 || pctx->texture_unmap != driver_texture_unmap) {
		fprintf(stderr, "genode: context with other map functions, "
		                "reads of window buffers fail in it\n");
		return pctx;
	}

	pctx->texture_map   = window_texture_map;
	pctx->texture_unmap = window_texture_unmap;

	return pctx;
}


static void unregister_window_buffer(struct dri2_genode_surface *genode_surf)
{
	for (unsigned i = 0; i < 2; i++)
		if (genode_surf->half[i])
			unregister_window_target(genode_surf->half[i]->texture);
}


/**
 * Make the two halves of the buffer of a FLIPPED window render targets
 *
 * \return NULL, or why the buffer cannot be rendered into directly
 */
static char const *import_window_buffer(_EGLDisplay *disp,
                                        struct dri2_genode_surface *genode_surf,
                                        struct Genode_egl_window_flipped *window)
{
	struct dri2_egl_display *dri2_dpy = dri2_egl_display(disp);

	/* rows of a linear render target are aligned to 64 bytes (v7+) */
	if (window->stride % 64)
		return "stride is no multiple of 64";

	unsigned long const half_bytes = dri2_genode_half_bytes(window);
	unsigned long const size       = (2*half_bytes + 4095) & ~4095UL;

	genode_surf->dma_buf = genode_drm_import_dataspace(window->ds_cap, size);
	if (genode_surf->dma_buf < 0) {
		static char reason[48];
		snprintf(reason, sizeof reason, "import failed (errno %d)", errno);
		return reason;
	}

	/*
	 * DRM_FORMAT_XRGB8888 is PIPE_FORMAT_B8G8R8X8_UNORM in Mesa, the format
	 * of the back image: bytes B G R X in memory. The render target is as
	 * wide as the window, its rows are 'stride' bytes apart.
	 */
	for (unsigned i = 0; i < 2; i++) {
		int      fd     = genode_surf->dma_buf;
		int      stride = window->stride;
		int      offset = (int)(i*half_bytes);
		unsigned error  = 0;

		genode_surf->half[i] =
			dri2_from_dma_bufs(dri2_dpy->dri_screen_render_gpu,
			                   window->width, window->height,
			                   DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR,
			                   &fd, 1, &stride, &offset,
			                   __DRI_YUV_COLOR_SPACE_UNDEFINED,
			                   __DRI_YUV_RANGE_UNDEFINED,
			                   __DRI_YUV_CHROMA_SITING_UNDEFINED,
			                   __DRI_YUV_CHROMA_SITING_UNDEFINED,
			                   0, &error, NULL);
		if (!genode_surf->half[i])
			return "buffer not usable as render target";
	}

	/*
	 * Write back what the CPU may have left in the cache for the buffer
	 * before the GPU writes it (a dirty line written back later would
	 * overwrite a frame).
	 */
	cache_clean_invalidate(window->addr, 2*half_bytes);

	/* CPU reads of the halves (glReadPixels) */
	for (unsigned i = 0; i < 2; i++)
		register_window_target(genode_surf->half[i]->texture,
		                       window->addr + i*half_bytes, window->stride);

	return NULL;
}


static void release_window_buffer(struct dri2_genode_surface *genode_surf)
{
	unregister_window_buffer(genode_surf);

	for (unsigned i = 0; i < 2; i++) {
		if (genode_surf->half[i])
			dri2_destroy_image(genode_surf->half[i]);
		genode_surf->half[i] = NULL;
	}

	if (genode_surf->dma_buf >= 0)
		genode_drm_close(genode_surf->dma_buf);
	genode_surf->dma_buf = -1;
}


static _EGLSurface *panfrost_create_window_surface(_EGLDisplay *disp,
                                                   _EGLConfig *conf,
                                                   void *native_window,
                                                   const EGLint *attrib_list)
{
	_EGLSurface *surf =
		dri2_genode_create_window_surface(disp, conf, native_window, attrib_list);
	if (!surf)
		return NULL;

	struct dri2_genode_surface       *genode_surf = dri2_genode_surface(surf);
	struct Genode_egl_window_flipped *flipped     =
		dri2_genode_flipped(&genode_surf->base);

	if (!flipped)
		return surf;

	char const *reason = import_window_buffer(disp, genode_surf, flipped);
	if (!reason)
		return surf;

	/* render into the back image and copy into the hidden half */
	release_window_buffer(genode_surf);
	fprintf(stderr, "genode: window of %dx%d (stride %d) is copied at swap: %s\n",
	        flipped->width, flipped->height, flipped->stride, reason);

	if (dri2_genode_create_back_image(disp, &genode_surf->base))
		return surf;

	dri2_genode_destroy_surface(disp, surf);
	return NULL;
}


static EGLBoolean panfrost_destroy_surface(_EGLDisplay *disp, _EGLSurface *surf)
{
	int const dma_buf = dri2_genode_surface(surf)->dma_buf;

	unregister_window_buffer(dri2_genode_surface(surf));

	/* destroys the drawable and the render targets */
	EGLBoolean const result = dri2_genode_destroy_surface(disp, surf);

	if (dma_buf >= 0)
		genode_drm_close(dma_buf);

	return result;
}


static int panfrost_image_get_buffers(struct dri_drawable *drawable,
                                      unsigned int format, uint32_t *stamp,
                                      void *loader_private, uint32_t buffer_mask,
                                      struct __DRIimageList *buffers)
{
	struct dri2_genode_surface *genode_surf = loader_private;

	(void)drawable; (void)format; (void)stamp; (void)buffer_mask;

	buffers->image_mask = __DRI_IMAGE_BUFFER_BACK;
	buffers->front      = NULL;
	buffers->back       = genode_surf->half[0]
	                    ? genode_surf->half[genode_surf->hidden]
	                    : genode_surf->base.back_image;

	return 1;
}


static void panfrost_flush_front_buffer(struct dri_drawable *drawable,
                                        void *loader_private)
{
	(void)drawable; (void)loader_private;
}


static unsigned panfrost_get_capability(void *loader_private, enum dri_loader_cap cap)
{
	(void)loader_private;

	switch (cap) {
	case DRI_LOADER_CAP_RGBA_ORDERING: return 1;
	default:                           return 0;
	}
}


static const __DRIimageLoaderExtension image_loader_extension = {
	.base = { __DRI_IMAGE_LOADER, 2 },

	.getBuffers       = panfrost_image_get_buffers,
	.flushFrontBuffer = panfrost_flush_front_buffer,
	.getCapability    = panfrost_get_capability,
};


static const __DRIextension *image_loader_extensions[] = {
	&image_loader_extension.base,
	&image_lookup_extension.base,
	NULL,
};


static const struct dri2_egl_display_vtbl display_vtbl = {
	.create_window_surface = panfrost_create_window_surface,
	.create_pixmap_surface = dri2_genode_create_pixmap_surface,
	.destroy_surface       = panfrost_destroy_surface,
	.create_image          = dri2_create_image_khr,
	.swap_interval         = dri2_genode_swap_interval,
	.swap_buffers          = panfrost_swap_buffers,
	.get_dri_drawable      = dri2_surface_get_dri_drawable,
};


EGLBoolean dri2_initialize_genode_backend(_EGLDisplay *disp)
{
	struct dri2_egl_display *dri2_dpy = dri2_egl_display(disp);

	/*
	 * EGL tries a second time with software rendering forced when the first
	 * initialization failed. This back end has the GPU only; software
	 * rendering is the back end 'mesa26_gpu-softpipe'.
	 */
	if (disp->Options.ForceSoftware)
		return _eglError(EGL_NOT_INITIALIZED,
		                 "genode: panfrost back end has no software rendering");

	/* select the panthor back end of libdrm26, opens the Gpu session */
	libdrm26_init_panthor();

	/*
	 * No DRM device node exists that EGL could enumerate, the display is
	 * attached to the software EGL device (affects EGL_EXT_device_query
	 * only).
	 */
	disp->Device = _eglFindDevice(-1, true);

	dri2_dpy->fd_render_gpu  = LIBDRM26_PANTHOR_FD;
	dri2_dpy->fd_display_gpu = LIBDRM26_PANTHOR_FD;
	dri2_dpy->driver_name    = strdup("panfrost");
	if (!dri2_dpy->driver_name)
		return _eglError(EGL_BAD_ALLOC, "genode: panfrost");

	/* a hardware driver: 'swrast' stays false, the screen type is DRI3 */
	dri2_detect_swrast_kopper(disp);

	dri2_dpy->loader_extensions = image_loader_extensions;

	if (!dri2_create_screen(disp))
		return _eglError(EGL_NOT_INITIALIZED, "genode: failed to create screen");

	dri2_setup_screen(disp);
	dri2_setup_swap_interval(disp, 1);

	/* contexts serve reads of window buffers ('window_texture_map') */
	struct pipe_screen *screen = dri2_dpy->dri_screen_render_gpu->base.screen;
	if (!driver_context_create) {
		driver_context_create  = screen->context_create;
		screen->context_create = window_context_create;
	}

	if (!dri2_genode_add_configs(disp))
		return _eglError(EGL_NOT_INITIALIZED, "genode: no usable configuration");

	/* filled last, no virtual function is called during initialization */
	dri2_dpy->vtbl = &display_vtbl;

	return EGL_TRUE;
}
