#
# Test of simdutf, simdjson, zmij, fast_float, llvm-libc, sqlite3,
# libjpeg-turbo, libwebp, and wuffs. The flags come from their pkg-config files.
#

PKGS := simdutf simdjson zmij fast_float llvm-libc sqlite3 libjpeg-turbo \
        libwebp libwebpdemux libwebpmux libsharpyuv wuffs

PKG_CFLAGS := $(shell pkg-config --cflags $(PKGS))

# arm_neon.h of the tool chain as system header (no warnings)
GCC_INC := $(shell $(CC) -print-file-name=include)

all: test-deps

test-deps: main.cc test_data.h
	$(CXX) $(PKG_CFLAGS) -isystem $(GCC_INC) $(CPPFLAGS) $(CXXFLAGS) $< -o $@
