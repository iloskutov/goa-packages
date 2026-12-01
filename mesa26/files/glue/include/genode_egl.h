/*
 * \brief  Interface between the EGL platform "genode" of Mesa 26 and its
 *         back ends (mesa26_gpu-<driver>.lib.so)
 * \author Ivan Loskutov
 * \date   2026-10-08
 *
 * The platform code (egl/platform.c, part of egl26.lib.so) loads the library
 * 'mesa26_gpu.lib.so' and calls 'dri2_initialize_genode_backend'. Which
 * driver that is, is decided by the ROM route of that name:
 * 'mesa26_gpu-softpipe.lib.so' or 'mesa26_gpu-panfrost.lib.so'.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _MESA26__GENODE_EGL_H_
#define _MESA26__GENODE_EGL_H_

#include <egl_dri2.h>

/* name the EGL platform asks the dynamic linker for */
#define GENODE_EGL_BACKEND_LIB "mesa26_gpu.lib.so"

/**
 * Surface of the platform
 *
 * Mesa's surface plus the state of a window of type FLIPPED
 * ('Genode_egl_window_flipped'): the half of the window buffer the next
 * frame goes to and, for a hardware driver that renders into the buffer
 * directly, the buffer as dma-buf and one render target per half. Without
 * these render targets, the driver renders into 'back_image' (or the
 * software back end into its own buffer) and the frame is copied into the
 * hidden half.
 *
 * The native window is copied at creation and 'base.g_win' points to the
 * copy: the application may free or reuse its structure while the surface
 * lives (until its deferred destruction), so nothing reads it later.
 */
struct dri2_genode_surface
{
	struct dri2_egl_surface base;     /* first member, freed with it */
	union {
		struct Genode_egl_window         window;
		struct Genode_egl_window_flipped flipped;  /* if type is FLIPPED */
	} win;                            /* copy of the native window */
	int                     hidden;   /* half the next frame goes to */
	int                     dma_buf;  /* descriptor of libdrm26, or -1 */
	struct dri_image       *half[2];  /* render targets in the window buffer */
};

static inline struct dri2_genode_surface *dri2_genode_surface(_EGLSurface *surf)
{
	return (struct dri2_genode_surface *)surf;
}

/**
 * Window of type FLIPPED of a surface (the surface's copy), or NULL
 */
static inline struct Genode_egl_window_flipped *
dri2_genode_flipped(struct dri2_egl_surface *surf)
{
	return surf->g_win->type == FLIPPED
	       ? (struct Genode_egl_window_flipped *)surf->g_win : NULL;
}

/**
 * Bytes of one half of the buffer of a FLIPPED window
 */
static inline unsigned long
dri2_genode_half_bytes(struct Genode_egl_window_flipped const *win)
{
	return (unsigned long)win->height*win->stride;
}

/**
 * Bytes per row of the pixel buffer of a window
 */
static inline int dri2_genode_stride(struct dri2_egl_surface *surf)
{
	struct Genode_egl_window_flipped const *flipped = dri2_genode_flipped(surf);

	return flipped ? flipped->stride : surf->g_win->width*4;
}

/**
 * Entry of a back end: create the DRI screen and the EGL configurations
 */
EGLBoolean dri2_initialize_genode_backend(_EGLDisplay *disp);

/*
 * Helpers of the platform code for the back ends
 */

_EGLSurface *dri2_genode_create_window_surface(_EGLDisplay *disp, _EGLConfig *conf,
                                               void *native_window,
                                               const EGLint *attrib_list);

_EGLSurface *dri2_genode_create_pixmap_surface(_EGLDisplay *disp, _EGLConfig *conf,
                                               void *native_pixmap,
                                               const EGLint *attrib_list);

EGLBoolean dri2_genode_destroy_surface(_EGLDisplay *disp, _EGLSurface *surf);

/**
 * Create the private render target ('back_image') of a hardware driver
 *
 * \return false on error ('_eglError' called)
 */
bool dri2_genode_create_back_image(_EGLDisplay *disp, struct dri2_egl_surface *surf);

EGLBoolean dri2_genode_swap_interval(_EGLDisplay *disp, _EGLSurface *surf,
                                     EGLint interval);

/**
 * Add the EGL configurations whose color buffer has the layout of Genode's
 * pixel buffers (32 bit, blue in the lowest byte)
 *
 * \return number of configurations added
 */
unsigned dri2_genode_add_configs(_EGLDisplay *disp);

/**
 * Copy 'h' rows of 'bytes' bytes
 */
void dri2_genode_copy_rows(char const *src, int src_stride,
                           char *dst, int dst_stride, int bytes, int h);

#endif /* _MESA26__GENODE_EGL_H_ */
