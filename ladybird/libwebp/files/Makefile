#
# libwebp as the shared libraries of upstream's build: libsharpyuv, libwebp
# (decoder and encoder), libwebpdemux, and libwebpmux. The Neon code paths are
# always enabled on arm64, multi-threading uses pthreads. Like upstream's
# autotools build, only the WEBP_EXTERN functions are exported. Goa provides CC,
# CPPFLAGS, and CFLAGS.
#

WEBP := libwebp

# arm_neon.h of the tool chain as system header (no warnings)
GCC_INC := $(shell $(CC) -print-file-name=include)

INC  := -I$(WEBP) -I$(WEBP)/src -isystem $(GCC_INC)
DEFS := -DWEBP_USE_THREAD -fvisibility=hidden

SHARPYUV_SRC := $(wildcard $(WEBP)/sharpyuv/*.c)
WEBP_SRC     := $(foreach D,dec dsp enc utils,$(wildcard $(WEBP)/src/$D/*.c))
DEMUX_SRC    := $(wildcard $(WEBP)/src/demux/*.c)
MUX_SRC      := $(wildcard $(WEBP)/src/mux/*.c)

obj = $(addprefix obj/,$(1:.c=.o))

LIBS := libsharpyuv.lib.so libwebp.lib.so libwebpdemux.lib.so libwebpmux.lib.so

all: $(LIBS)

obj/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(INC) $(DEFS) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

libsharpyuv.lib.so: $(call obj,$(SHARPYUV_SRC))
	$(CC) -shared -Wl,-soname=$@ $^ -o $@

libwebp.lib.so: $(call obj,$(WEBP_SRC)) libsharpyuv.lib.so
	$(file >obj/libwebp.rsp,$(call obj,$(WEBP_SRC)))
	$(CC) -shared -Wl,-soname=$@ @obj/libwebp.rsp -L. -l:libsharpyuv.lib.so -o $@

libwebpdemux.lib.so: $(call obj,$(DEMUX_SRC)) libwebp.lib.so
	$(CC) -shared -Wl,-soname=$@ $(call obj,$(DEMUX_SRC)) -L. -l:libwebp.lib.so -o $@

libwebpmux.lib.so: $(call obj,$(MUX_SRC)) libwebp.lib.so
	$(CC) -shared -Wl,-soname=$@ $(call obj,$(MUX_SRC)) -L. -l:libwebp.lib.so -o $@
