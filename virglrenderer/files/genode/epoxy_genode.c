/*
 * \brief  libepoxy's lookup of EGL and GL functions on Genode
 * \author Ivan Loskutov
 * \date   2026-11-18
 *
 * Mesa's EGL (egl26) hands out every EGL and GL function by
 * eglGetProcAddress, so libepoxy opens no library (patch epoxy_genode).
 * Kept out of libepoxy's sources: their headers redefine the EGL functions.
 *
 * SPDX-License-Identifier: MIT
 */

#include <EGL/egl.h>

void *epoxy_genode_get_proc_address(const char *name);

void *epoxy_genode_get_proc_address(const char *name)
{
	return (void *)eglGetProcAddress(name);
}
