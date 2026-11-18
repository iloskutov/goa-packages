/*
 * \brief  Test of virglrenderer on Mesa, without a VM
 * \author Ivan Loskutov
 * \date   2026-11-18
 *
 * The program hands out GLES contexts of Mesa's EGL without a surface
 * (EGL_KHR_surfaceless_context), as the VMM will. It reads virgl's caps,
 * creates a 64x64 render target, submits a command stream as a guest's
 * virtio-gpu driver would (a surface on it, the framebuffer state, a clear),
 * reads the target back and checks the colour, and waits for a fence. Prints
 * "virgl_test: PASS" or "virgl_test: FAIL".
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/uio.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <virgl/virglrenderer.h>
#include <virgl/virgl_hw.h>
#include <virgl/virgl_protocol.h>

/* capset id of virtio-gpu (Linux uapi virtio_gpu.h) */
enum { VIRTIO_GPU_CAPSET_VIRGL2 = 2 };

enum { W = 64, H = 64, CTX = 1, RES = 1, SURFACE = 2, FENCE = 7 };

/* pipe_texture_target and pipe clear flags of gallium */
enum { PIPE_TEXTURE_2D = 2, PIPE_CLEAR_COLOR0 = 1 << 2 };

static EGLDisplay dpy;
static EGLConfig  config;
static EGLContext main_ctx;
static uint32_t   last_fence;
static int        failures;

static void check(int cond, char const *what)
{
	printf("virgl_test:   %s: %s\n", what, cond ? "ok" : "FAILED");
	if (!cond) failures++;
}

static void write_fence(void *cookie, uint32_t fence)
{
	(void)cookie;
	last_fence = fence;
}

static virgl_renderer_gl_context create_gl_context(void *cookie, int scanout,
                                                   struct virgl_renderer_gl_ctx_param *p)
{
	(void)cookie; (void)scanout;
	EGLint const attribs[] = { EGL_CONTEXT_MAJOR_VERSION, p->major_ver,
	                           EGL_CONTEXT_MINOR_VERSION, p->minor_ver, EGL_NONE };
	EGLContext ctx = eglCreateContext(dpy, config, p->shared ? main_ctx : EGL_NO_CONTEXT, attribs);
	printf("virgl_test: GLES %d.%d context%s: %s\n", p->major_ver, p->minor_ver,
	       p->shared ? " (shared)" : "", ctx != EGL_NO_CONTEXT ? "created" : "FAILED");
	return ctx == EGL_NO_CONTEXT ? NULL : (virgl_renderer_gl_context)ctx;
}

static void destroy_gl_context(void *cookie, virgl_renderer_gl_context ctx)
{
	(void)cookie;
	eglDestroyContext(dpy, (EGLContext)ctx);
}

static int make_current(void *cookie, int scanout, virgl_renderer_gl_context ctx)
{
	(void)cookie; (void)scanout;
	return eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, (EGLContext)ctx) ? 0 : -1;
}

static struct virgl_renderer_callbacks callbacks = {
	.version            = 1,
	.write_fence        = write_fence,
	.create_gl_context  = create_gl_context,
	.destroy_gl_context = destroy_gl_context,
	.make_current       = make_current,
};

static uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

static int egl_setup(void)
{
	dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	EGLint major = 0, minor = 0;
	if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, &major, &minor))
		return -1;

	char const *ext = eglQueryString(dpy, EGL_EXTENSIONS);
	check(ext && strstr(ext, "EGL_KHR_surfaceless_context") != NULL,
	      "EGL_KHR_surfaceless_context");

	if (!eglBindAPI(EGL_OPENGL_ES_API)) return -1;

	EGLint const attribs[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE };
	EGLint count = 0;
	if (!eglChooseConfig(dpy, attribs, &config, 1, &count) || count < 1)
		return -1;

	EGLint const ctx_attribs[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE };
	main_ctx = eglCreateContext(dpy, config, EGL_NO_CONTEXT, ctx_attribs);
	if (main_ctx == EGL_NO_CONTEXT) return -1;
	return eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, main_ctx) ? 0 : -1;
}

int main(void)
{
	/* each line at once: the log shows how far the test came */
	setvbuf(stdout, NULL, _IONBF, 0);

	if (egl_setup()) {
		printf("virgl_test: EGL setup failed (0x%x)\n", (unsigned)eglGetError());
		printf("virgl_test: FAIL\n");
		return 1;
	}

	/* the cookie must not be NULL */
	int const err = virgl_renderer_init(&dpy, VIRGL_RENDERER_USE_GLES, &callbacks);
	check(err == 0, "virgl_renderer_init");
	if (err) { printf("virgl_test: FAIL\n"); return 1; }

	uint32_t max_ver = 0, max_size = 0;
	virgl_renderer_get_cap_set(VIRTIO_GPU_CAPSET_VIRGL2, &max_ver, &max_size);
	printf("virgl_test: capset VIRGL2 version %u, %u bytes\n", max_ver, max_size);
	check(max_size > 0, "capset VIRGL2");
	if (max_size) {
		uint32_t *caps = calloc(1, max_size);
		virgl_renderer_fill_caps(VIRTIO_GPU_CAPSET_VIRGL2, max_ver, caps);
		struct virgl_caps_v2 const *v2 = (struct virgl_caps_v2 const *)caps;
		printf("virgl_test: glsl_level %u, max_texture_2d_size %u\n",
		       v2->v1.glsl_level, v2->max_texture_2d_size);
		free(caps);
	}

	check(virgl_renderer_context_create(CTX, 4, "test") == 0, "context_create");

	struct virgl_renderer_resource_create_args args = {
		.handle = RES, .target = PIPE_TEXTURE_2D, .format = VIRGL_FORMAT_B8G8R8X8_UNORM,
		.bind = VIRGL_BIND_RENDER_TARGET, .width = W, .height = H, .depth = 1,
		.array_size = 1, .last_level = 0, .nr_samples = 0, .flags = 0 };
	static uint32_t backing[W * H];
	struct iovec iov = { backing, sizeof(backing) };
	check(virgl_renderer_resource_create(&args, &iov, 1) == 0, "resource_create");
	virgl_renderer_ctx_attach_resource(CTX, RES);

	/* clear to red 1.0, green 0.0, blue 0.5 */
	uint32_t cmd[] = {
		VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SURFACE, VIRGL_OBJ_SURFACE_SIZE),
		SURFACE, RES, VIRGL_FORMAT_B8G8R8X8_UNORM, 0, 0,
		VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0, VIRGL_SET_FRAMEBUFFER_STATE_SIZE(1)),
		1, 0, SURFACE,
		VIRGL_CMD0(VIRGL_CCMD_CLEAR, 0, VIRGL_OBJ_CLEAR_SIZE),
		PIPE_CLEAR_COLOR0, f2u(1.0f), f2u(0.0f), f2u(0.5f), f2u(1.0f), 0, 0, 0,
	};
	check(virgl_renderer_submit_cmd(cmd, CTX, sizeof(cmd) / 4) == 0, "submit_cmd");

	struct virgl_box box = { 0, 0, 0, W, H, 1 };
	memset(backing, 0, sizeof(backing));
	check(virgl_renderer_transfer_read_iov(RES, CTX, 0, 0, 0, &box, 0, &iov, 1) == 0,
	      "transfer_read_iov");

	/* B8G8R8X8: blue in the lowest byte */
	uint32_t const px = backing[(H / 2) * W + W / 2] & 0xffffff;
	printf("virgl_test: pixel 0x%06x\n", px);
	int const b = px & 0xff, g = (px >> 8) & 0xff, r = (px >> 16) & 0xff;
	check(r == 0xff && g == 0 && (b == 0x7f || b == 0x80), "cleared colour");

	check(virgl_renderer_create_fence(FENCE, CTX) == 0, "create_fence");
	for (int i = 0; i < 100 && last_fence != FENCE; i++)
		virgl_renderer_poll();
	check(last_fence == FENCE, "fence signalled");

	virgl_renderer_ctx_detach_resource(CTX, RES);
	virgl_renderer_resource_unref(RES);
	virgl_renderer_context_destroy(CTX);
	virgl_renderer_cleanup(&dpy);

	printf("virgl_test: %s\n", failures ? "FAIL" : "PASS");
	return failures ? 1 : 0;
}
