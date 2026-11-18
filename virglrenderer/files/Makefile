#
# virglrenderer.lib.so: virglrenderer (vrend) with libepoxy in one library.
# Goa provides CC, CPPFLAGS, CFLAGS, and CROSS_DEV_PREFIX.
#
# SPDX-License-Identifier: MIT
#

V := lib/virgl/src
E := lib/epoxy

EPOXY_SRC := $(E)/src/dispatch_common.c $(E)/src/dispatch_egl.c \
             generated/epoxy/src/gl_generated_dispatch.c \
             generated/epoxy/src/egl_generated_dispatch.c \
             genode/epoxy_genode.c

EPOXY_INC := -Igenode/epoxy -I$(E)/include -Igenerated/epoxy/include -I$(E)/src \
             -Igenerated/epoxy/src

VIRGL_SRC := $(addprefix $(V)/, \
             gallium/auxiliary/cso_cache/cso_cache.c \
             gallium/auxiliary/cso_cache/cso_hash.c \
             gallium/auxiliary/tgsi/tgsi_build.c \
             gallium/auxiliary/tgsi/tgsi_dump.c \
             gallium/auxiliary/tgsi/tgsi_info.c \
             gallium/auxiliary/tgsi/tgsi_iterate.c \
             gallium/auxiliary/tgsi/tgsi_parse.c \
             gallium/auxiliary/tgsi/tgsi_sanity.c \
             gallium/auxiliary/tgsi/tgsi_scan.c \
             gallium/auxiliary/tgsi/tgsi_strings.c \
             gallium/auxiliary/tgsi/tgsi_text.c \
             gallium/auxiliary/tgsi/tgsi_util.c \
             gallium/auxiliary/util/u_debug_describe.c \
             gallium/auxiliary/util/u_format.c \
             gallium/auxiliary/util/u_hash_table.c \
             gallium/auxiliary/util/u_texture.c \
             mesa/util/anon_file.c \
             mesa/util/bitscan.c \
             mesa/util/hash_table.c \
             mesa/util/os_file.c \
             mesa/util/os_misc.c \
             mesa/util/ralloc.c \
             mesa/util/u_cpu_detect.c \
             mesa/util/u_debug.c \
             mesa/util/u_math.c \
             virgl_context.c \
             virgl_fence.c \
             virgl_resource.c \
             virgl_util.c \
             virglrenderer.c \
             vrend/iov.c \
             vrend/vrend_blitter.c \
             vrend/vrend_debug.c \
             vrend/vrend_decode.c \
             vrend/vrend_formats.c \
             vrend/vrend_object.c \
             vrend/vrend_renderer.c \
             vrend/vrend_shader.c \
             vrend/vrend_tweaks.c \
             vrend/vrend_winsys.c) \
             generated/virgl/src/gallium/u_format_table.c

VIRGL_INC := -Igenode/virgl -I$(V) -I$(V)/drm -I$(V)/drm/drm-uapi -I$(V)/gallium/auxiliary \
             -I$(V)/gallium/auxiliary/util -I$(V)/gallium/include -I$(V)/mesa \
             -I$(V)/mesa/compat -I$(V)/mesa/pipe -I$(V)/mesa/util -I$(V)/vrend \
             -I$(V)/venus \
             -Igenerated/virgl/src -Igenerated/virgl/src/gallium \
             -I$(E)/include -Igenerated/epoxy/include

OPT := -std=gnu11 -fPIC -fno-strict-aliasing -DNDEBUG -D_FILE_OFFSET_BITS=64 \
       -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers

obj/epoxy/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(EPOXY_INC) $(CPPFLAGS) $(CFLAGS) $(OPT) -DEPOXY_GENODE -fvisibility=hidden -c $< -o $@

obj/virgl/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(VIRGL_INC) $(CPPFLAGS) $(CFLAGS) $(OPT) -imacros genode/virgl/config.h -DHAVE_CONFIG_H=1 -fvisibility=hidden -c $< -o $@

OBJS := $(addprefix obj/epoxy/,$(EPOXY_SRC:.c=.o)) $(addprefix obj/virgl/,$(VIRGL_SRC:.c=.o))

all: virglrenderer.lib.so

virglrenderer.lib.so: $(OBJS)
	$(CC) -shared -Wl,-soname=$@ $(OBJS) -l:egl26.lib.so -l:mesa26.lib.so -o $@

-include $(OBJS:.o=.d)

.PHONY: all
