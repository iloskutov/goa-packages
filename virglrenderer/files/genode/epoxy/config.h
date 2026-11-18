/*
 * \brief  libepoxy's configuration on Genode: EGL only
 * \author Ivan Loskutov
 * \date   2026-11-18
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#define ENABLE_EGL 1
#define ENABLE_GLX 0
#define ENABLE_X11 0
#define EPOXY_PUBLIC __attribute__((visibility("default"))) extern
#define HAVE_KHRPLATFORM_H
#define PACKAGE_NAME    "libepoxy"
#define PACKAGE_STRING  "libepoxy-1.5.10"
#define PACKAGE_VERSION "1.5.10"
