/*
 * \brief  Virtio GPU with virgl: the renderer
 * \author Ivan Loskutov
 * \date   2026-11-18
 *
 * A pthread of the VMM, in the libc (Mesa, virglrenderer). It owns a
 * surfaceless GLES context of Mesa's EGL and hands out more to
 * virglrenderer, executes the commands of both queues in order, and answers
 * them. The command structures are those of Linux's uapi virtio_gpu.h.
 */

/*
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#include <base/trace/events.h>
#include <libc/component.h>

#include <timer_session/connection.h>

#include <virtio_gpu_virgl.h>
#include <edid.h>

/* libc, Mesa, virglrenderer */
#include <pthread.h>
#include <stdlib.h>
#include <stddef.h>
#include <sys/uio.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
extern "C" {
#include <virgl/virglrenderer.h>  /* no extern "C" of its own */
#include <virgl/virgl_hw.h>
}

using namespace Vmm;

namespace {

	enum Cmd : uint32_t {
		GET_DISPLAY_INFO = 0x0100, RESOURCE_CREATE_2D, RESOURCE_UNREF,
		SET_SCANOUT, RESOURCE_FLUSH, TRANSFER_TO_HOST_2D,
		RESOURCE_ATTACH_BACKING, RESOURCE_DETACH_BACKING, GET_CAPSET_INFO,
		GET_CAPSET, GET_EDID, RESOURCE_ASSIGN_UUID,

		CTX_CREATE = 0x0200, CTX_DESTROY, CTX_ATTACH_RESOURCE,
		CTX_DETACH_RESOURCE, RESOURCE_CREATE_3D, TRANSFER_TO_HOST_3D,
		TRANSFER_FROM_HOST_3D, SUBMIT_3D,

		UPDATE_CURSOR = 0x0300, MOVE_CURSOR,

		OK_NODATA = 0x1100, OK_DISPLAY_INFO, OK_CAPSET_INFO, OK_CAPSET,
		OK_EDID, OK_RESOURCE_UUID,

		ERR_UNSPEC = 0x1200, ERR_OUT_OF_MEMORY, ERR_INVALID_SCANOUT_ID,
		ERR_INVALID_RESOURCE_ID, ERR_INVALID_CONTEXT_ID, ERR_INVALID_PARAMETER,
	};

	enum { FLAG_FENCE = 1, CAPSET_VIRGL = 1, CAPSET_VIRGL2 = 2 };

	/* name of a command's duration in the trace ('Trace_duration') */
	char const *cmd_name(uint32_t type)
	{
		switch (type) {
		case GET_DISPLAY_INFO:        return "virgl GET_DISPLAY_INFO";
		case RESOURCE_CREATE_2D:      return "virgl RESOURCE_CREATE_2D";
		case RESOURCE_UNREF:          return "virgl RESOURCE_UNREF";
		case SET_SCANOUT:             return "virgl SET_SCANOUT";
		case RESOURCE_FLUSH:          return "virgl RESOURCE_FLUSH";
		case TRANSFER_TO_HOST_2D:     return "virgl TRANSFER_TO_HOST_2D";
		case RESOURCE_ATTACH_BACKING: return "virgl RESOURCE_ATTACH_BACKING";
		case RESOURCE_DETACH_BACKING: return "virgl RESOURCE_DETACH_BACKING";
		case GET_CAPSET_INFO:         return "virgl GET_CAPSET_INFO";
		case GET_CAPSET:              return "virgl GET_CAPSET";
		case RESOURCE_ASSIGN_UUID:    return "virgl RESOURCE_ASSIGN_UUID";
		case CTX_CREATE:              return "virgl CTX_CREATE";
		case CTX_DESTROY:             return "virgl CTX_DESTROY";
		case CTX_ATTACH_RESOURCE:     return "virgl CTX_ATTACH_RESOURCE";
		case CTX_DETACH_RESOURCE:     return "virgl CTX_DETACH_RESOURCE";
		case RESOURCE_CREATE_3D:      return "virgl RESOURCE_CREATE_3D";
		case TRANSFER_TO_HOST_3D:     return "virgl TRANSFER_TO_HOST_3D";
		case TRANSFER_FROM_HOST_3D:   return "virgl TRANSFER_FROM_HOST_3D";
		case SUBMIT_3D:               return "virgl SUBMIT_3D";
		default:                      return "virgl <unknown>";
		}
	}

	/*
	 * A duration in the trace (fxt_trace: checkpoints of type START and
	 * END), 'data' at the start, e.g. the guest context
	 */
	struct Trace_duration
	{
		char const *name;

		Trace_duration(char const *name, unsigned long data) : name(name) {
			Genode::Trace::Checkpoint(name, data, nullptr,
			                          Genode::Trace::Checkpoint::START); }

		~Trace_duration() {
			Genode::Trace::Checkpoint(name, 0, nullptr,
			                          Genode::Trace::Checkpoint::END); }

		Trace_duration(Trace_duration const &) = delete;
		Trace_duration &operator = (Trace_duration const &) = delete;
	};

	struct Hdr  { uint32_t type, flags; uint64_t fence_id; uint32_t ctx_id;
	              uint8_t ring_idx, pad[3]; };
	struct Vrect { uint32_t x, y, w, h; };
	struct Box  { uint32_t x, y, z, w, h, d; };

	struct Display_info { Hdr hdr; struct { Vrect r; uint32_t enabled, flags; } pmodes[16]; };
	struct Get_edid     { Hdr hdr; uint32_t scanout, pad; };
	struct Edid_resp    { Hdr hdr; uint32_t size, pad; uint8_t edid[1024]; };
	struct Create_2d    { Hdr hdr; uint32_t resource_id, format, width, height; };
	struct Unref        { Hdr hdr; uint32_t resource_id, pad; };
	struct Set_scanout  { Hdr hdr; Vrect r; uint32_t scanout_id, resource_id; };
	struct Flush        { Hdr hdr; Vrect r; uint32_t resource_id, pad; };
	struct Transfer_2d  { Hdr hdr; Vrect r; uint64_t offset; uint32_t resource_id, pad; };
	struct Attach       { Hdr hdr; uint32_t resource_id, nr_entries; };
	struct Mem_entry    { uint64_t addr; uint32_t length, pad; };
	struct Detach       { Hdr hdr; uint32_t resource_id, pad; };
	struct Assign_uuid  { Hdr hdr; uint32_t resource_id, pad; };
	struct Uuid_resp    { Hdr hdr; Shared_buffers::Uuid uuid; };
	struct Capset_info  { Hdr hdr; uint32_t capset_index, pad; };
	struct Capset_info_resp { Hdr hdr; uint32_t capset_id, max_version, max_size, pad; };
	struct Capset       { Hdr hdr; uint32_t capset_id, capset_version; };
	struct Ctx_create   { Hdr hdr; uint32_t nlen, context_init; char debug_name[64]; };
	struct Ctx_resource { Hdr hdr; uint32_t resource_id, pad; };
	struct Create_3d    { Hdr hdr; uint32_t resource_id, target, format, bind, width,
	                      height, depth, array_size, last_level, nr_samples, flags, pad; };
	struct Transfer_3d  { Hdr hdr; Box box; uint64_t offset; uint32_t resource_id,
	                      level, stride, layer_stride; };
	struct Submit_3d    { Hdr hdr; uint32_t size, pad; };
}


struct Virtio_gpu_virgl_device::Renderer
{
	Virtio_gpu_virgl_device &dev;

	EGLDisplay dpy      { EGL_NO_DISPLAY };
	EGLConfig  config   { };
	EGLContext main_ctx { EGL_NO_CONTEXT };

	uint32_t fence_signalled { 0 };

	/* the GL context virglrenderer made current last ('_make_current') */
	EGLContext current_gl { EGL_NO_CONTEXT };

	/* per guest context: the GL context of its last SUBMIT_3D */
	struct { uint32_t ctx; EGLContext gl; } gl_of[64] { };

	/* the guest context of the last SUBMIT_3D */
	uint32_t last_submit_ctx { 0 };

	EGLContext _gl_of(uint32_t ctx) const
	{
		auto const &e = gl_of[ctx % 64];
		return (ctx && e.ctx == ctx) ? e.gl : EGL_NO_CONTEXT;
	}

	/*
	 * The context a resource was attached to first, by the resource ID
	 * modulo the table's size: the scanout is read through the context
	 * that renders it (a compositor's; context 0 does not see its
	 * rendering, softpipe, 2026-11-18). A slot keeps its resource until
	 * that is detached or destroyed: the scanout's buffers are created
	 * early and live long, a later resource of the same slot must not take
	 * it.
	 *
	 * Never read through a context that does not have the resource:
	 * virglrenderer then puts that context into its error state for good,
	 * and every later SUBMIT_3D of it fails (the guest app's rendering
	 * dies, 2026-11-30: the browser, SurfaceFlinger, SystemUI).
	 */
	enum { RES_CTX_ENTRIES = 1024 };
	struct { uint32_t res, ctx; } res_ctx[RES_CTX_ENTRIES] { };

	/* 0 if not known */
	uint32_t _ctx_of(uint32_t res) const
	{
		auto const &e = res_ctx[res % RES_CTX_ENTRIES];
		return e.res == res ? e.ctx : 0;
	}

	/* requests held back for their fence, in order */
	Fifo<Request> fenced { };

	struct {
		uint32_t resource;   /* 0: off */
		Vrect    rect;
		uint32_t ctx;        /* the context its rendering is read through */
	} scanout { 0, { }, 0 };

	/* the part of the scanout of frames not read back ('_flush') */
	Gui::Rect skipped { };

	/*
	 * The frames go straight into the GUI buffer: the GPU blits the scanout
	 * into the hidden half of a FLIPPED window of Mesa (the buffer imported
	 * by the GPU driver), 'eglSwapBuffers' waits for it and flips
	 * ('_flip'), in the GL context that drew the frame. Without the
	 * window, the frames are read back.
	 */
	EGLSurface           flip_surface { EGL_NO_SURFACE };
	Dataspace_capability flip_ds      { };

	static void _flip(Genode_egl_window_flipped *win, int half)
	{
		((Renderer *)win->flip_arg)->dev.show_half(half);
	}

	/* while fences are pending, the thread polls them every millisecond */
	Timer::Connection timer;

	pthread_t thread { };

	/*
	 * virglrenderer's callbacks
	 */

	static Renderer &_r(void *cookie) { return *(Renderer *)cookie; }

	static void _write_fence(void *cookie, uint32_t fence)
	{
		_r(cookie).fence_signalled = fence;
	}

	static virgl_renderer_gl_context _create_gl_context(void *cookie, int,
	                                                     virgl_renderer_gl_ctx_param *p)
	{
		Renderer &r = _r(cookie);
		EGLint const attribs[] = { EGL_CONTEXT_MAJOR_VERSION, p->major_ver,
		                           EGL_CONTEXT_MINOR_VERSION, p->minor_ver, EGL_NONE };
		/*
		 * All contexts share with the renderer's own one: virglrenderer
		 * creates the resources in its context 0 ('shared' not set) and
		 * renders to them in the guest's contexts ('shared' set), as with
		 * Qemu, which shares every context with the current one
		 */
		EGLContext ctx = eglCreateContext(r.dpy, r.config, r.main_ctx, attribs);
		return ctx == EGL_NO_CONTEXT ? nullptr : (virgl_renderer_gl_context)ctx;
	}

	static void _destroy_gl_context(void *cookie, virgl_renderer_gl_context ctx)
	{
		Renderer &r = _r(cookie);
		for (auto &e : r.gl_of) if (e.gl == (EGLContext)ctx) e = { };
		eglDestroyContext(r.dpy, (EGLContext)ctx);
	}

	static int _make_current(void *cookie, int, virgl_renderer_gl_context ctx)
	{
		_r(cookie).current_gl = (EGLContext)ctx;
		return eglMakeCurrent(_r(cookie).dpy, EGL_NO_SURFACE, EGL_NO_SURFACE,
		                      (EGLContext)ctx) ? 0 : -1;
	}

	void _make_gl_current(EGLContext ctx)
	{
		eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx);
	}

	/*
	 * Blit the scanout into the FLIPPED window and show it, false if it
	 * must be read back (format, orientation)
	 */
	bool _flush_flip(uint32_t res)
	{
		virgl_renderer_resource_info info { };
		if (virgl_renderer_resource_get_info((int)res, &info) || !info.tex_id)
			return false;

		enum { Y_0_TOP = 1 };
		if ((info.flags & Y_0_TOP)
		 || (info.virgl_format != VIRGL_FORMAT_B8G8R8X8_UNORM
		  && info.virgl_format != VIRGL_FORMAT_B8G8R8A8_UNORM))
			return false;

		/*
		 * The blit goes in the GL context that drew the frame: each context
		 * has a GPU queue of its own, in that one the blit follows the frame
		 * without a fence. The window is bound to the context for the blit
		 * and stays bound, the context is still the current one of
		 * virglrenderer (it does not draw into the window, only into its
		 * framebuffer objects).
		 */
		EGLContext render = _gl_of(scanout.ctx);
		if (render == EGL_NO_CONTEXT)
			render = _gl_of(last_submit_ctx);
		if (render == EGL_NO_CONTEXT)
			render = current_gl;

		bool ok = (eglGetCurrentContext() == render
		        && eglGetCurrentSurface(EGL_DRAW) == flip_surface);
		if (!ok) {
			Trace_duration const trace { "virgl flip make_current", 0 };
			ok = eglMakeCurrent(dpy, flip_surface, flip_surface, render);
		}

		if (ok) {
			/* the state of virglrenderer's context that the blit changes */
			GLint read_fb = 0, draw_fb = 0;
			glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fb);
			glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_fb);
			GLboolean const scissor = glIsEnabled(GL_SCISSOR_TEST);
			GLboolean const discard = glIsEnabled(GL_RASTERIZER_DISCARD);
			if (scissor) glDisable(GL_SCISSOR_TEST);
			if (discard) glDisable(GL_RASTERIZER_DISCARD);

			Trace_duration blit_trace { "virgl flip blit", 0 };

			GLuint fbo = 0;
			glGenFramebuffers(1, &fbo);
			glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
			glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
			                       GL_TEXTURE_2D, info.tex_id, 0);
			ok = glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
			if (ok) {
				Gui::Area const area = dev.area();
				GLint const w = (GLint)min(info.width,  (uint32_t)area.w);
				GLint const h = (GLint)min(info.height, (uint32_t)area.h);

				/* the scanout's first row is the top, the window's the bottom */
				glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
				glBlitFramebuffer(0, 0, w, h, 0, h, w, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
				ok = glGetError() == GL_NO_ERROR;
			}
			glDeleteFramebuffers(1, &fbo);

			glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read_fb);
			glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw_fb);
			if (scissor) glEnable(GL_SCISSOR_TEST);
			if (discard) glEnable(GL_RASTERIZER_DISCARD);

			/* waits for the GPU, flips ('_flip') */
			if (ok) {
				Trace_duration const trace { "virgl flip swap", 0 };
				ok = eglSwapBuffers(dpy, flip_surface);
			}
		}

		/* virglrenderer's current context, if the frame came from another */
		if (render != current_gl || !ok) {
			Trace_duration const trace { "virgl flip make_current back", 0 };
			_make_gl_current(current_gl);
		}

		if (!ok) {
			static bool warned = false;
			if (!warned)
				warning("virgl: blit into the flipped window failed, reading back");
			warned = true;
		}
		return ok;
	}

	virgl_renderer_callbacks callbacks {
		.version             = 1,
		.write_fence         = _write_fence,
		.create_gl_context   = _create_gl_context,
		.destroy_gl_context  = _destroy_gl_context,
		.make_current        = _make_current,
		.get_drm_fd          = nullptr,
		.write_context_fence = nullptr,
		.get_server_fd       = nullptr,
		.get_egl_display     = nullptr,
	};

	bool init()
	{
		dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
		EGLint major = 0, minor = 0;
		if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, &major, &minor)) {
			error("virgl: no EGL display");
			return false;
		}

		eglBindAPI(EGL_OPENGL_ES_API);

		EGLint const attribs[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE };
		EGLint count = 0;
		EGLint const ctx_attribs[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE };
		bool ok = eglChooseConfig(dpy, attribs, &config, 1, &count) && count > 0;
		if (ok) {
			main_ctx = eglCreateContext(dpy, config, EGL_NO_CONTEXT, ctx_attribs);
			ok = main_ctx != EGL_NO_CONTEXT;
		}
		if (ok)
			ok = eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, main_ctx);
		current_gl = main_ctx;
		if (!ok) {
			error("virgl: no surfaceless GLES 3 context (", Hex(eglGetError()), ")");
			return false;
		}

		/*
		 * Integer vertex attributes as integer inputs of the shaders:
		 * virglrenderer does so only for the GL vendor "ARM" (Mali's own
		 * driver); Mesa's Panfrost on the same GPU reads them wrong as
		 * floats, e.g. the texture coordinates of Android's glyphs
		 */
		setenv("VIRGL_USE_INTEGER", "1", 1);

		int const err = virgl_renderer_init(this, VIRGL_RENDERER_USE_GLES, &callbacks);
		if (err) {
			error("virgl: virgl_renderer_init failed (", err, ")");
			return false;
		}
		log("virgl: renderer on EGL of ", eglQueryString(dpy, EGL_VENDOR));

		/* the FLIPPED window over the GUI buffer, see '_flush_flip' */
		{
			Byte_range_ptr const fb = dev.framebuffer();
			flip_ds = dev.fb_cap();

			Genode_egl_window_flipped win { };
			win.width    = dev.area().w;
			win.height   = dev.area().h;
			win.addr     = (unsigned char *)fb.start;
			win.type     = FLIPPED;
			win.stride   = (int)dev.stride();
			win.ds_cap   = &flip_ds;
			win.flip     = _flip;
			win.flip_arg = this;

			flip_surface = eglCreateWindowSurface(dpy, config,
			                                      (EGLNativeWindowType)&win, nullptr);
			if (flip_surface == EGL_NO_SURFACE)
				warning("virgl: no flipped window (", Hex(eglGetError()),
				        "), the frames are read back");
			else
				log("virgl: frames go into the GUI buffer by the GPU (flipped window)");
		}
		return true;
	}

	/*
	 * Request helpers
	 */

	template <typename T>
	static T const *_cmd(Request &r)
	{
		return r.data_size >= sizeof(T) ? (T const *)r.data : nullptr;
	}

	/* write 'size' bytes of 'src' into the writable buffers of 'r' */
	static void _respond(Request &r, void const *src, size_t size)
	{
		char const *s = (char const *)src;
		size_t done = 0;
		for (unsigned i = 0; i < r.write_count && done < size; i++) {
			size_t const n = min(size - done, r.write[i].size);
			memcpy(r.write[i].ptr, s + done, n);
			done += n;
		}
		r.written = done;
	}

	static void _respond_type(Request &r, uint32_t type, Hdr const *cmd)
	{
		Hdr resp { };
		resp.type = type;
		if (cmd && (cmd->flags & FLAG_FENCE)) {
			resp.flags    = FLAG_FENCE;
			resp.fence_id = cmd->fence_id;
			resp.ctx_id   = cmd->ctx_id;
		}
		_respond(r, &resp, sizeof(resp));
	}

	/*
	 * Commands
	 */

	uint32_t _display_info(Request &r)
	{
		Display_info info { };
		info.hdr.type             = OK_DISPLAY_INFO;
		info.pmodes[0].r          = { 0, 0, (uint32_t)dev.area().w, (uint32_t)dev.area().h };
		info.pmodes[0].enabled    = 1;
		_respond(r, &info, sizeof(info));
		return 0;
	}

	/* the one mode of the display at the configured rate */
	uint32_t _edid(Request &r)
	{
		Get_edid const *c = _cmd<Get_edid>(r);
		if (!c || c->scanout != 0) return ERR_INVALID_SCANOUT_ID;

		Edid::Timing const t { (unsigned)dev.area().w, (unsigned)dev.area().h,
		                       dev.refresh_hz() };
		if (!t.valid()) return ERR_INVALID_PARAMETER;

		Edid_resp resp { };
		resp.hdr.type = OK_EDID;
		resp.size     = Edid::SIZE;
		Edid::generate(resp.edid, t);
		_respond(r, &resp, sizeof(resp));
		return 0;
	}

	uint32_t _capset_info(Request &r)
	{
		Capset_info const *c = _cmd<Capset_info>(r);
		if (!c || c->capset_index > 1) return ERR_INVALID_PARAMETER;

		Capset_info_resp resp { };
		resp.hdr.type  = OK_CAPSET_INFO;
		resp.capset_id = c->capset_index == 0 ? CAPSET_VIRGL : CAPSET_VIRGL2;
		virgl_renderer_get_cap_set(resp.capset_id, &resp.max_version, &resp.max_size);
		_respond(r, &resp, sizeof(resp));
		return 0;
	}

	uint32_t _capset(Request &r)
	{
		Capset const *c = _cmd<Capset>(r);
		if (!c) return ERR_INVALID_PARAMETER;

		uint32_t max_ver = 0, max_size = 0;
		virgl_renderer_get_cap_set(c->capset_id, &max_ver, &max_size);
		if (!max_size || c->capset_version > max_ver) return ERR_INVALID_PARAMETER;

		size_t const size = sizeof(Hdr) + max_size;
		char *buf = (char *)calloc(1, size);
		((Hdr *)buf)->type = OK_CAPSET;
		virgl_renderer_fill_caps(c->capset_id, c->capset_version, buf + sizeof(Hdr));
		_respond(r, buf, size);
		free(buf);
		return 0;
	}

	uint32_t _create_2d(Request &r)
	{
		Create_2d const *c = _cmd<Create_2d>(r);
		if (!c || !c->resource_id) return ERR_INVALID_PARAMETER;

		virgl_renderer_resource_create_args args { };
		args.handle     = c->resource_id;
		args.target     = 2;                        /* PIPE_TEXTURE_2D */
		args.format     = c->format;
		args.bind       = VIRGL_BIND_RENDER_TARGET; /* as Qemu */
		args.width      = c->width;
		args.height     = c->height;
		args.depth      = 1;
		args.array_size = 1;
		args.flags      = 1;                        /* VIRTIO_GPU_RESOURCE_FLAG_Y_0_TOP */
		return virgl_renderer_resource_create(&args, nullptr, 0) ? (uint32_t)ERR_OUT_OF_MEMORY : 0u;
	}

	uint32_t _create_3d(Request &r)
	{
		Create_3d const *c = _cmd<Create_3d>(r);
		if (!c || !c->resource_id) return ERR_INVALID_PARAMETER;

		virgl_renderer_resource_create_args args { };
		args.handle     = c->resource_id;
		args.target     = c->target;
		args.format     = c->format;
		args.bind       = c->bind;
		args.width      = c->width;
		args.height     = c->height;
		args.depth      = c->depth;
		args.array_size = c->array_size;
		args.last_level = c->last_level;
		args.nr_samples = c->nr_samples;
		args.flags      = c->flags;
		return virgl_renderer_resource_create(&args, nullptr, 0) ? (uint32_t)ERR_OUT_OF_MEMORY : 0u;
	}

	void _detach(uint32_t resource)
	{
		iovec *iov = nullptr;
		int    num = 0;
		dev.shared_buffers().remove(resource);
		virgl_renderer_resource_detach_iov(resource, &iov, &num);
		free(iov);
	}

	uint32_t _unref(Request &r)
	{
		Unref const *c = _cmd<Unref>(r);
		if (!c) return ERR_INVALID_PARAMETER;
		if (scanout.resource == c->resource_id) scanout.resource = 0;
		if (res_ctx[c->resource_id % RES_CTX_ENTRIES].res == c->resource_id)
			res_ctx[c->resource_id % RES_CTX_ENTRIES] = { };
		_detach(c->resource_id);
		virgl_renderer_resource_unref(c->resource_id);
		return 0;
	}

	uint32_t _attach_backing(Request &r)
	{
		Attach const *c = _cmd<Attach>(r);
		if (!c) return ERR_INVALID_PARAMETER;

		size_t const needed = sizeof(Attach) + c->nr_entries * sizeof(Mem_entry);
		if (!c->nr_entries || r.data_size < needed) return ERR_INVALID_PARAMETER;

		Mem_entry const *e = (Mem_entry const *)(r.data + sizeof(Attach));
		iovec *iov = (iovec *)calloc(c->nr_entries, sizeof(iovec));
		try {
			for (unsigned i = 0; i < c->nr_entries; i++) {
				Byte_range_ptr const local =
					dev.ram().to_local_range({ (char *)e[i].addr, e[i].length });
				iov[i] = { local.start, local.num_bytes };
			}
		} catch (...) {
			free(iov);
			return ERR_INVALID_PARAMETER;
		}
		if (virgl_renderer_resource_attach_iov(c->resource_id, iov, (int)c->nr_entries)) {
			free(iov);
			return ERR_INVALID_RESOURCE_ID;
		}

		using Range = Shared_buffers::Range;
		static_assert(sizeof(Range) == sizeof(iovec)
		           && offsetof(Range, start) == offsetof(iovec, iov_base)
		           && offsetof(Range, size)  == offsetof(iovec, iov_len));
		dev.shared_buffers().add(c->resource_id, (Range const *)iov, c->nr_entries);
		return 0;
	}

	/* the guest exports the resource as DMABUF */
	uint32_t _assign_uuid(Request &r)
	{
		Assign_uuid const *c = _cmd<Assign_uuid>(r);
		if (!c) return ERR_INVALID_PARAMETER;

		uint32_t err = ERR_INVALID_RESOURCE_ID;
		dev.shared_buffers().with_uuid(c->resource_id, [&] (Shared_buffers::Uuid const &uuid) {
			Uuid_resp resp { };
			resp.hdr.type = OK_RESOURCE_UUID;
			resp.uuid     = uuid;
			_respond(r, &resp, sizeof(resp));
			err = 0;
		});
		return err;
	}

	uint32_t _detach_backing(Request &r)
	{
		Detach const *c = _cmd<Detach>(r);
		if (!c) return ERR_INVALID_PARAMETER;
		_detach(c->resource_id);
		return 0;
	}

	uint32_t _set_scanout(Request &r)
	{
		Set_scanout const *c = _cmd<Set_scanout>(r);
		if (!c) return ERR_INVALID_PARAMETER;
		if (c->scanout_id != 0) return ERR_INVALID_SCANOUT_ID;
		scanout.resource = c->resource_id;
		scanout.rect     = c->r;

		/* a flip between buffers of the same compositor keeps its context */
		if (uint32_t const ctx = _ctx_of(c->resource_id))
			scanout.ctx = ctx;
		return 0;
	}

	uint32_t _flush(Request &r)
	{
		Flush const *c = _cmd<Flush>(r);
		if (!c) return ERR_INVALID_PARAMETER;
		if (!scanout.resource || c->resource_id != scanout.resource) return 0;

		/* the flushed part of the scanout, clipped to the GUI buffer */
		Gui::Area const area = dev.area();
		if (c->r.x >= (uint32_t)area.w || c->r.y >= (uint32_t)area.h) return 0;
		Gui::Rect rect { Gui::Point((int)c->r.x, (int)c->r.y),
		                 Gui::Area(min(c->r.w, (uint32_t)area.w - c->r.x),
		                           min(c->r.h, (uint32_t)area.h - c->r.y)) };

		/*
		 * A frame that a newer flush of the same resource waits behind is not
		 * read back, its part goes with the newer one: a backlog shows the
		 * latest frame at once instead of every stale frame late
		 */
		if (skipped.valid())
			rect = Gui::Rect::compound(skipped, rect);
		if (dev.flush_pending(c->resource_id)) {
			skipped = rect;
			return 0;
		}
		skipped = { };

		/* a whole frame into the hidden half (both halves hold full frames) */
		if (flip_surface != EGL_NO_SURFACE) {
			Trace_duration const trace { "virgl flush_flip", c->resource_id };
			if (_flush_flip(c->resource_id))
				return 0;
		}

		Trace_duration const trace { "virgl read back", c->resource_id };

		uint32_t const x = rect.x1(), y = rect.y1(), w = rect.w(), h = rect.h();

		Byte_range_ptr const fb = dev.framebuffer();
		iovec iov { fb.start, fb.num_bytes };
		virgl_box box { x, y, 0, w, h, 1 };
		uint32_t const stride = (uint32_t)dev.stride();
		uint64_t const offset = (uint64_t)y * stride + x * 4;
		uint32_t const ctx = scanout.ctx;
		if ((!ctx || virgl_renderer_transfer_read_iov(c->resource_id, ctx, 0, stride,
		                                                    0, &box, offset, &iov, 1))
		 && virgl_renderer_transfer_read_iov(c->resource_id, 0, 0, stride, 0, &box,
		                                     offset, &iov, 1))
			return ERR_INVALID_RESOURCE_ID;

		dev.refresh(Gui::Rect { Gui::Point((int)x, (int)y), Gui::Area(w, h) });
		static bool first = true;
		if (first) {
			first = false;
			log("virgl: first flush ", x, ",", y, " ", w, "x", h, " pixel ",
			    Hex(*(uint32_t *)(fb.start + (y + h/2) * stride + (x + w/2) * 4)));
		}
		return 0;
	}

	uint32_t _transfer_to_host_2d(Request &r)
	{
		Transfer_2d const *c = _cmd<Transfer_2d>(r);
		if (!c) return ERR_INVALID_PARAMETER;
		virgl_box box { c->r.x, c->r.y, 0, c->r.w, c->r.h, 1 };
		return virgl_renderer_transfer_write_iov(c->resource_id, 0, 0, 0, 0, &box,
		                                         c->offset, nullptr, 0)
		       ? (uint32_t)ERR_INVALID_PARAMETER : 0u;
	}

	uint32_t _ctx_create(Request &r)
	{
		Ctx_create const *c = _cmd<Ctx_create>(r);
		if (!c) return ERR_INVALID_PARAMETER;
		uint32_t const nlen = min(c->nlen, (uint32_t)sizeof(c->debug_name));
		return virgl_renderer_context_create(c->hdr.ctx_id, nlen, c->debug_name)
		       ? (uint32_t)ERR_INVALID_CONTEXT_ID : 0u;
	}

	uint32_t _ctx_resource(Request &r, bool attach)
	{
		Ctx_resource const *c = _cmd<Ctx_resource>(r);
		if (!c) return ERR_INVALID_PARAMETER;
		auto &e = res_ctx[c->resource_id % RES_CTX_ENTRIES];
		if (attach) {
			virgl_renderer_ctx_attach_resource((int)c->hdr.ctx_id, (int)c->resource_id);
			if (!e.res) e = { c->resource_id, c->hdr.ctx_id };
		} else {
			virgl_renderer_ctx_detach_resource((int)c->hdr.ctx_id, (int)c->resource_id);
			if (e.res == c->resource_id && e.ctx == c->hdr.ctx_id) e = { };
		}
		return 0;
	}

	/*
	 * The guest pages of an upload in one piece. For scattered pages,
	 * virglrenderer allocates a copy at each upload, and each of its pages
	 * costs a page fault: 12 ms for a plane of a 1080p frame. This buffer
	 * stays.
	 */
	enum { MAX_UPLOAD = 32*1024*1024 };

	char  *upload      { nullptr };
	size_t upload_size { 0 };

	/* false if virglrenderer has to do it */
	bool _gather(Transfer_3d const &c, iovec &iov)
	{
		virgl_renderer_resource_info info { };
		if (c.level || c.box.d != 1 || c.box.h < 2 /* also buffers */
		 || virgl_renderer_resource_get_info((int)c.resource_id, &info))
			return false;

		/* it copies these in any case */
		enum { Y_0_TOP = 1 };
		if ((info.flags & Y_0_TOP)
		 || info.virgl_format == VIRGL_FORMAT_B8G8R8X8_UNORM
		 || info.virgl_format == VIRGL_FORMAT_B8G8R8A8_UNORM)
			return false;

		uint64_t const stride = c.stride ? c.stride : info.stride;
		uint64_t const wanted = stride*c.box.h;
		if (wanted > MAX_UPLOAD)
			return false;

		bool ok = false;
		dev.shared_buffers().with_own_ranges(c.resource_id,
			[&] (Shared_buffers::Range const *ranges, unsigned count) {

			uint64_t total = 0;
			for (unsigned i = 0; i < count; i++) total += ranges[i].size;

			if (count < 2 || !wanted || c.offset >= total)
				return;

			size_t const size = (size_t)min(wanted, total - c.offset);
			if (size > upload_size) {
				free(upload);
				upload      = (char *)malloc(size);
				upload_size = upload ? size : 0;
			}
			if (!upload)
				return;

			uint64_t skip = c.offset;
			size_t   done = 0;
			for (unsigned i = 0; i < count && done < size; i++) {
				if (skip >= ranges[i].size) { skip -= ranges[i].size; continue; }
				size_t const n = min(size - done, ranges[i].size - (size_t)skip);
				::memcpy(upload + done, ranges[i].start + skip, n);
				done += n;
				skip  = 0;
			}
			iov = { upload, size };
			ok  = true;
		});
		return ok;
	}

	uint32_t _transfer_3d(Request &r, bool to_host)
	{
		Transfer_3d const *c = _cmd<Transfer_3d>(r);
		if (!c) return ERR_INVALID_PARAMETER;
		virgl_box box { c->box.x, c->box.y, c->box.z, c->box.w, c->box.h, c->box.d };

		iovec iov { };
		if (to_host && _gather(*c, iov))
			return virgl_renderer_transfer_write_iov(c->resource_id, c->hdr.ctx_id, (int)c->level,
			                                         c->stride, c->layer_stride, &box, 0, &iov, 1)
			     ? (uint32_t)ERR_INVALID_PARAMETER : 0u;

		int const err = to_host
			? virgl_renderer_transfer_write_iov(c->resource_id, c->hdr.ctx_id, (int)c->level,
			                                    c->stride, c->layer_stride, &box,
			                                    c->offset, nullptr, 0)
			: virgl_renderer_transfer_read_iov(c->resource_id, c->hdr.ctx_id, c->level,
			                                   c->stride, c->layer_stride, &box,
			                                   c->offset, nullptr, 0);
		return err ? (uint32_t)ERR_INVALID_PARAMETER : 0u;
	}

	uint32_t _submit_3d(Request &r)
	{
		Submit_3d const *c = _cmd<Submit_3d>(r);
		if (!c || r.data_size < sizeof(Submit_3d) + c->size || (c->size & 3))
			return ERR_INVALID_PARAMETER;

		/* r.data is heap memory, the commands behind the header are aligned */
		int const err = virgl_renderer_submit_cmd(r.data + sizeof(Submit_3d),
		                                          (int)c->hdr.ctx_id, (int)(c->size / 4));

		/* the GL context the guest context draws in, for '_flush_flip' */
		gl_of[c->hdr.ctx_id % 64] = { c->hdr.ctx_id, current_gl };
		last_submit_ctx = c->hdr.ctx_id;

		return err ? (uint32_t)ERR_INVALID_PARAMETER : 0u;
	}

	/* execute one request, true if it is answered now */
	bool execute(Request &r)
	{
		Hdr const *hdr = _cmd<Hdr>(r);
		if (!hdr) { _respond_type(r, ERR_INVALID_PARAMETER, nullptr); return true; }

		/* the cursor queue: no cursor */
		if (r.queue == CURSOR) { r.written = 0; return true; }

		uint32_t err = ERR_UNSPEC;
		Trace_duration const trace { cmd_name(hdr->type), hdr->ctx_id };
		switch (hdr->type) {
		case GET_DISPLAY_INFO:        err = _display_info(r);       if (!err) return true; break;
		case GET_EDID:                err = _edid(r);               if (!err) return true; break;
		case GET_CAPSET_INFO:         err = _capset_info(r);        if (!err) return true; break;
		case GET_CAPSET:              err = _capset(r);             if (!err) return true; break;
		case RESOURCE_ASSIGN_UUID:    err = _assign_uuid(r);        if (!err) return true; break;
		case RESOURCE_CREATE_2D:      err = _create_2d(r);          break;
		case RESOURCE_CREATE_3D:      err = _create_3d(r);          break;
		case RESOURCE_UNREF:          err = _unref(r);              break;
		case RESOURCE_ATTACH_BACKING: err = _attach_backing(r);     break;
		case RESOURCE_DETACH_BACKING: err = _detach_backing(r);     break;
		case SET_SCANOUT:             err = _set_scanout(r);        break;
		case RESOURCE_FLUSH:          err = _flush(r);              break;
		case TRANSFER_TO_HOST_2D:     err = _transfer_to_host_2d(r); break;
		case CTX_CREATE:              err = _ctx_create(r);         break;
		case CTX_DESTROY:
			virgl_renderer_context_destroy(hdr->ctx_id);
			if (gl_of[hdr->ctx_id % 64].ctx == hdr->ctx_id) gl_of[hdr->ctx_id % 64] = { };
			/* its ID may come again for another context */
			if (scanout.ctx == hdr->ctx_id) scanout.ctx = 0;
			for (auto &e : res_ctx) if (e.ctx == hdr->ctx_id) e = { };
			err = 0; break;
		case CTX_ATTACH_RESOURCE:     err = _ctx_resource(r, true);  break;
		case CTX_DETACH_RESOURCE:     err = _ctx_resource(r, false); break;
		case TRANSFER_TO_HOST_3D:     err = _transfer_3d(r, true);   break;
		case TRANSFER_FROM_HOST_3D:   err = _transfer_3d(r, false);  break;
		case SUBMIT_3D:               err = _submit_3d(r);           break;
		default:
			warning("virgl: unknown command ", Hex(hdr->type));
		}

		if (err) {
			_respond_type(r, err, hdr);
			return true;
		}

		/* a fenced command is answered once its fence signalled */
		if (hdr->flags & FLAG_FENCE) {
			r.fence = hdr->fence_id;
			Trace_duration const trace { "virgl create_fence", hdr->ctx_id };
			virgl_renderer_create_fence((int)(uint32_t)hdr->fence_id, hdr->type);
			_respond_type(r, OK_NODATA, hdr);
			return false;
		}

		_respond_type(r, OK_NODATA, hdr);
		return true;
	}

	/* answer the fenced requests whose fence signalled */
	void retire_fences()
	{
		{
			Trace_duration const trace { "virgl poll", 0 };
			virgl_renderer_poll();
		}
		for (;;) {
			Request *head = nullptr;
			fenced.head([&] (Request &f) { head = &f; });
			if (!head || (uint32_t)head->fence > fence_signalled)
				return;
			fenced.remove(*head);
			dev.answer(*head);
		}
	}

	void _execute_and_answer(Request &r)
	{
		if (execute(r)) {
			/* keep the order behind earlier fenced requests */
			if (fenced.empty()) dev.answer(r);
			else { r.fence = 0; fenced.enqueue(r); }
		} else {
			fenced.enqueue(r);
		}
	}

	void entry()
	{
		if (!init()) {
			error("virgl: the GPU answers no command");
			return;
		}

		for (;;) {
			if (fenced.empty()) {
				_execute_and_answer(dev.next_request());
				continue;
			}
			while (Request *r = dev.try_request())
				_execute_and_answer(*r);
			retire_fences();
			if (!fenced.empty())
				timer.msleep(1);
		}
	}

	static void *_entry(void *arg)
	{
		((Renderer *)arg)->entry();
		return nullptr;
	}

	Renderer(Virtio_gpu_virgl_device &dev, Env &env) : dev(dev), timer(env)
	{
		Libc::with_libc([&] {
			pthread_attr_t attr;
			pthread_attr_init(&attr);
			pthread_attr_setstacksize(&attr, 768*1024);
			if (pthread_create(&thread, &attr, _entry, this))
				error("virgl: no render thread");
		});
	}

	Renderer(Renderer const &) = delete;
	Renderer &operator = (Renderer const &) = delete;
};


Virtio_gpu_virgl_device::Virtio_gpu_virgl_device(const char * const  name,
                                                 const uint64_t      addr,
                                                 const uint64_t      size,
                                                 unsigned            irq,
                                                 Cpu                &cpu,
                                                 Space              &bus,
                                                 Ram                &ram,
                                                 Virtio_device_list &list,
                                                 Env                &env,
                                                 Heap               &heap,
                                                 Shared_buffers     &shared_buffers,
                                                 Gui::Connection    &gui,
                                                 Gui::Area           display,
                                                 unsigned            refresh_hz)
:
	Virtio_device<Virtio_gpu_virgl_queue, 2>(name, addr, size, irq, cpu, bus,
	                                         ram, list, GPU),
	_env(env), _heap(heap), _ram(ram), _shared_buffers(shared_buffers), _gui(gui),
	_size(display.valid() ? display : Gui::Area(1, 1)),
	_refresh_hz(refresh_hz),
	_answered_handler(cpu, env.ep(), *this, &Virtio_gpu_virgl_device::_handle_answered)
{
	enum : uint32_t { VIRTIO_GPU_F_VIRGL = 1u << 0, VIRTIO_GPU_F_EDID = 1u << 1,
	                  VIRTIO_GPU_F_RESOURCE_UUID = 1u << 2 };
	_dev_feature.set(VIRTIO_GPU_F_VIRGL | VIRTIO_GPU_F_RESOURCE_UUID
	                 | (refresh_hz ? uint32_t(VIRTIO_GPU_F_EDID) : 0));

	using Command = Gui::Session::Command;
	auto show = [&] {
		_gui.enqueue<Command::Geometry>(_view.id(), Gui::Rect { { }, _size });
		_gui.enqueue<Command::Front>(_view.id());
		_gui.execute();
	};

	/*
	 * The window manager lays out the window once the view is shown; until
	 * then it reports the view's own size, 1x1. Without a layout within 2
	 * seconds (a window manager that keeps the client's size), the display
	 * is 1280x800.
	 */
	if (!display.valid()) {
		Gui::Area const own = _size;
		show();

		Timer::Connection timer { _env };
		timer.sigh(_window_handler);
		timer.trigger_once(2*1000*1000);
		_gui.info_sigh(_window_handler);

		auto laid_out = [&] {
			Gui::Area const a = _window_area();
			return a.valid() && a != own; };

		uint64_t const start_ms = timer.elapsed_ms();
		while (!laid_out() && timer.elapsed_ms() - start_ms < 2000)
			_env.ep().wait_and_dispatch_one_io_signal();

		_gui.info_sigh(Signal_context_capability());
		_size = laid_out() ? _window_area() : Gui::Area(1280, 800);
		log("virgl: display ", _size);
	}

	/* two frames, rows of a multiple of 64 bytes ('show_half') */
	_stride = ((size_t)_size.w * 4 + 63) & ~(size_t)63;
	_gui.buffer({ .area = Gui::Area((unsigned)(_stride / 4), 2*_size.h), .alpha = false });
	_fb_cap = _gui.framebuffer.dataspace();
	_fb_ds.construct(_env.rm(), _fb_cap);
	show();

	_renderer = new (_heap) Renderer(*this, env);
}


bool Virtio_gpu_virgl_device::flush_pending(uint32_t resource)
{
	enum { RESOURCE_FLUSH = 0x104, RESOURCE_OFFSET = 40 /* Hdr, Vrect */ };

	Genode::Mutex::Guard guard(_requests_mutex);

	bool found = false;
	_pending.for_each([&] (Request const &r) {
		if (found || r.queue != CONTROL || r.data_size < RESOURCE_OFFSET + 4)
			return;
		uint32_t type = 0, id = 0;
		memcpy(&type, r.data, 4);
		memcpy(&id, r.data + RESOURCE_OFFSET, 4);
		found = (type == RESOURCE_FLUSH && id == resource);
	});
	return found;
}


Gui::Area Virtio_gpu_virgl_device::_window_area()
{
	return _gui.window().convert<Gui::Area>(
		[&] (Gui::Rect rect) { return rect.area; },
		[&] (Gui::Undefined) { return Gui::Area(); });
}


Virtio_gpu_virgl_device::~Virtio_gpu_virgl_device()
{
	/* the renderer is not destroyed: the VMM ends with the VM */
}
