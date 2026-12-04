#
# HarfBuzz as one shared library, built from the amalgamated harfbuzz.cc
# without the optional dependencies (FreeType, ICU, glib, cairo, graphite).
# Goa provides CC, CXX, CPPFLAGS, CFLAGS, and CXXFLAGS.
#

#
# The options of HarfBuzz's meson build. Only the API (HB_EXTERN) is exported.
# The functions the meson build detects on Linux, present in Genode's libc.
#
HB_FLAGS := -fno-exceptions -fno-rtti -fno-threadsafe-statics \
            -fvisibility-inlines-hidden -fvisibility=hidden \
            '-DHB_EXTERN=__attribute__((visibility("default"))) extern' \
            -DHAVE_PTHREAD -DHAVE_UNISTD_H -DHAVE_SYS_MMAN_H -DHAVE_STDBOOL_H \
            -DHAVE_XLOCALE_H -DHAVE_ATEXIT -DHAVE_MPROTECT -DHAVE_SYSCONF \
            -DHAVE_GETPAGESIZE -DHAVE_MMAP -DHAVE_ISATTY -DHAVE_USELOCALE \
            -DHAVE_NEWLOCALE -DHAVE_SINCOSF

all: harfbuzz.lib.so

obj/harfbuzz.o: harfbuzz/src/harfbuzz.cc
	@mkdir -p $(dir $@)
	$(CXX) -Iharfbuzz/src $(CPPFLAGS) $(CXXFLAGS) $(HB_FLAGS) -c $< -o $@

harfbuzz.lib.so: obj/harfbuzz.o
	$(CXX) -shared -Wl,-soname=$@ $< -o $@
