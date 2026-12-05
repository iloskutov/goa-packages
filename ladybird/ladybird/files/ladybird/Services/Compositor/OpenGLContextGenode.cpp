/*
 * Copyright (c) 2026, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// Genode has no OpenGL ES for the browser (no ANGLE), so there is no WebGL: no context can be created.

#include <Compositor/OpenGLContext.h>

namespace Compositor {

struct OpenGLContext::Impl {
    AK_ALLOC_WITH_KMALLOC;
};

struct OpenGLContext::ColorBuffer { };

OpenGLContext::OpenGLContext(RefPtr<Gfx::SkiaBackendContext> skia_backend_context, Impl impl, WebGLVersion webgl_version, DrawingBufferOptions drawing_buffer_options)
    : m_skia_backend_context(move(skia_backend_context))
    , m_impl(make<Impl>(impl))
    , m_webgl_version(webgl_version)
    , m_drawing_buffer_options(drawing_buffer_options)
{
}

OpenGLContext::~OpenGLContext() = default;

void const* OpenGLContext::address_of_function(char const*) { return nullptr; }

OwnPtr<OpenGLContext> OpenGLContext::create(RefPtr<Gfx::SkiaBackendContext>, WebGLVersion, DrawingBufferOptions)
{
    return {};
}

void OpenGLContext::allocate_painting_surface_if_needed() { }
void OpenGLContext::make_current() { }
void OpenGLContext::flush_drawing_buffer() { }
void OpenGLContext::present_drawing_buffer(bool) { }
void OpenGLContext::set_size(Gfx::IntSize const& size) { m_size = size; }
RefPtr<Gfx::PaintingSurface> OpenGLContext::drawing_buffer_surface() { return {}; }
RefPtr<Gfx::PaintingSurface> OpenGLContext::presented_surface() { return {}; }
RefPtr<PresentableSurface> OpenGLContext::presented_presentable_surface() { return {}; }
u32 OpenGLContext::default_framebuffer() const { return 0; }
u32 OpenGLContext::default_renderbuffer() const { return 0; }
bool OpenGLContext::supports_pixel_buffer_objects() const { return false; }
bool OpenGLContext::supports_pack_subimage_parameters() const { return false; }
bool OpenGLContext::can_copy_images_into_textures() { return false; }
bool OpenGLContext::copy_image_into_bound_texture(SkImage const&, Gfx::IntSize, Gfx::IntSize, u32, i32, i32, i32, bool, bool) { return false; }

}
