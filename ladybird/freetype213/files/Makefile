#
# FreeType as the shared library freetype213.lib.so, with the modules of the
# default 'ftmodule.h'. Goa provides CC, CPPFLAGS, and CFLAGS.
#
# Options beyond the default 'ftoption.h': the zlib of Genode instead of the
# copy in src/gzip, libpng for color bitmap fonts (CBDT/sbix)
#

FT := freetype

SRC_C := $(addprefix $(FT)/src/, \
           autofit/autofit.c \
           base/ftbase.c base/ftbbox.c base/ftbdf.c base/ftbitmap.c \
           base/ftcid.c base/ftdebug.c base/ftfstype.c base/ftgasp.c \
           base/ftglyph.c base/ftgxval.c base/ftinit.c base/ftmm.c \
           base/ftotval.c base/ftpatent.c base/ftpfr.c base/ftstroke.c \
           base/ftsynth.c base/ftsystem.c base/fttype1.c base/ftwinfnt.c \
           bdf/bdf.c bzip2/ftbzip2.c cache/ftcache.c cff/cff.c \
           cid/type1cid.c gzip/ftgzip.c lzw/ftlzw.c pcf/pcf.c pfr/pfr.c \
           psaux/psaux.c pshinter/pshinter.c psnames/psnames.c \
           raster/raster.c sdf/sdf.c sfnt/sfnt.c smooth/smooth.c svg/svg.c \
           truetype/truetype.c type1/type1.c type42/type42.c \
           winfonts/winfnt.c)

# only the FT_EXPORT functions are visible, as with upstream's CMake build
CFLAGS_FT := -fvisibility=hidden

DEFS := -DFT2_BUILD_LIBRARY -DFT_CONFIG_OPTION_SYSTEM_ZLIB \
        -DFT_CONFIG_OPTION_USE_PNG

INC := -I$(FT)/include

OBJS := $(addprefix obj/,$(SRC_C:.c=.o))

all: freetype213.lib.so freetype2.pc

obj/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(INC) $(DEFS) $(CPPFLAGS) $(CFLAGS) $(CFLAGS_FT) -c $< -o $@

freetype213.lib.so: $(OBJS)
	$(CC) -shared -Wl,-soname=$@ $(OBJS) -o $@

freetype2.pc: freetype2.pc.in
	cp $< $@
