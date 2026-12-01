/*
 * \brief  Genode-specific EGL platform definitions
 * \author Norman Feske
 * \date   2010-07-01
 */

/*
 * Copyright (C) 2010-2018 Genode Labs GmbH
 *
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef __eglplatform_h_  /* include-guard named as on the other platforms */
#define __eglplatform_h_

#include <KHR/khrplatform.h>

#ifndef EGLAPI
#define EGLAPI KHRONOS_APICALL
#endif

#ifndef EGLAPIENTRY
#define EGLAPIENTRY  KHRONOS_APIENTRY
#endif
#define EGLAPIENTRYP EGLAPIENTRY*

typedef long  EGLNativeDisplayType;
typedef void *EGLNativePixmapType;


enum Surface_type {
	WINDOW,
	PIXMAP,
	FLIPPED  /* 'Genode_egl_window_flipped', known to the Mesa 26 platform only */
};

/*
 * 'type' must always be set by the application: the EGL platform of Mesa 26
 * reads a window of type FLIPPED as 'Genode_egl_window_flipped'.
 */
struct Genode_egl_window
{
	int width;
	int height;
	unsigned char *addr;
	enum Surface_type  type;
};

/*
 * Window whose buffer holds two frames, one above the other (2 * height
 * rows of 'stride' bytes, each frame 'width' pixels wide). The driver
 * renders into the hidden half and calls 'flip' once the frame in 'half'
 * (0 or 1) is complete and visible to the CPU. Passed to
 * 'eglCreateWindowSurface' with 'type' set to 'FLIPPED'. The buffer is
 * fixed for the life of the surface: a new buffer needs a new surface.
 * A GPU renders into the buffer directly only if 'stride' is a multiple of
 * 64, otherwise each frame is copied into the hidden half.
 *
 * The structure is read only during 'eglCreateWindowSurface', which copies
 * it; this includes the capability that 'ds_cap' points to. Afterwards the
 * application may free the structure. 'flip' is called with the copy, so
 * the callback finds its owner through 'flip_arg'.
 */
struct Genode_egl_window_flipped
{
	int width;
	int height;
	unsigned char *addr;          /* CPU address of the whole buffer (2 * height rows) */
	enum Surface_type type;       /* FLIPPED */
	int stride;                   /* bytes per row of the whole buffer, >= width * 4 */
	void *ds_cap;                 /* the buffer's dataspace capability (Genode::Dataspace_capability *) */
	void (*flip)(struct Genode_egl_window_flipped *, int half);  /* after the frame of 'half' is complete */
	void *flip_arg;               /* for the callback's owner */
};

typedef struct Genode_egl_window *EGLNativeWindowType;

/* EGL 1.2 types, renamed for consistency in EGL 1.3 */
typedef EGLNativeDisplayType NativeDisplayType;
typedef EGLNativePixmapType  NativePixmapType;
typedef EGLNativeWindowType  NativeWindowType;

typedef khronos_int32_t EGLint;

/* C++ / C typecast macros for special EGL handle values */
#if defined(__cplusplus)
#define EGL_CAST(type, value) (static_cast<type>(value))
#else
#define EGL_CAST(type, value) ((type) (value))
#endif

#endif /* __eglplatform_h_ */
