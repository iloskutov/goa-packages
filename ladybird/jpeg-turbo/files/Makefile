#
# libjpeg-turbo with its libjpeg API (v6.2, like upstream's default) as shared
# library, with arithmetic coding, and the Neon SIMD extensions (intrinsics).
# The TurboJPEG API is not built. Goa provides CC, CPPFLAGS, and CFLAGS.
#

VERSION        := 3.2.1
VERSION_NUMBER := 3002001

SRC := jpeg-turbo/src

# the sources of the library as listed by upstream's CMakeLists.txt
JPEG_SRC := jcapimin.c \
            $(foreach B,8 12 16,jcapistd-$B.c jccolor-$B.c jcdiffct-$B.c \
                                jclossls-$B.c jcmainct-$B.c jcprepct-$B.c \
                                jcsample-$B.c jdapistd-$B.c jdcolor-$B.c \
                                jddiffct-$B.c jdlossls-$B.c jdmainct-$B.c \
                                jdpostct-$B.c jdsample-$B.c jutils-$B.c) \
            $(foreach B,8 12,jccoefct-$B.c jcdctmgr-$B.c jdcoefct-$B.c \
                             jddctmgr-$B.c jdmerge-$B.c jfdctfst-$B.c \
                             jfdctint-$B.c jidctflt-$B.c jidctfst-$B.c \
                             jidctint-$B.c jidctred-$B.c jquant1-$B.c \
                             jquant2-$B.c) \
            jchuff.c jcicc.c jcinit.c jclhuff.c jcmarker.c jcmaster.c \
            jcomapi.c jcparam.c jcphuff.c jctrans.c jdapimin.c jdatadst.c \
            jdatasrc.c jdhuff.c jdicc.c jdinput.c jdlhuff.c jdmarker.c \
            jdmaster.c jdphuff.c jdtrans.c jerror.c jfdctflt.c jmemmgr.c \
            jmemnobs.c jpeg_nbits.c \
            jaricom.c jcarith.c jdarith.c

# the files of different sample sizes are wrappers in src/wrapper/
JPEG_SRC_FILES := $(foreach F,$(JPEG_SRC),$(if $(findstring -,$F),$(SRC)/wrapper/$F,$(SRC)/$F))

SIMD_SRC_FILES := $(addprefix jpeg-turbo/simd/, \
                    arm/jccolor-neon.c arm/jcgray-neon.c \
                    arm/aarch64/jchuff-neon.c arm/jcphuff-neon.c \
                    arm/jcsample-neon.c arm/jdcolor-neon.c arm/jdmerge-neon.c \
                    arm/jdsample-neon.c arm/jfdctfst-neon.c arm/jfdctint-neon.c \
                    arm/jidctfst-neon.c arm/jidctint-neon.c arm/jidctred-neon.c \
                    arm/jquanti-neon.c arm/aarch64/jsimdcpu.c jsimd.c)

OBJS := $(addprefix obj/,$(JPEG_SRC_FILES:.c=.o) $(SIMD_SRC_FILES:.c=.o))

GENERATED := include/jconfig.h gen/jconfigint.h gen/jversion.h gen/neon-compat.h

# arm_neon.h of the tool chain as system header (no warnings)
GCC_INC := $(shell $(CC) -print-file-name=include)

INC := -Iinclude -Igen -I$(SRC) -isystem $(GCC_INC)

all: jpeg-turbo.lib.so include/jpeglib.h include/jmorecfg.h include/jerror.h

#
# The generated headers, as upstream's CMake build configures them
#
include/jconfig.h: $(SRC)/jconfig.h.in
	@mkdir -p $(dir $@)
	sed -e 's/@JPEG_LIB_VERSION@/62/' -e 's/@VERSION@/$(VERSION)/' \
	    -e 's/@LIBJPEG_TURBO_VERSION_NUMBER@/$(VERSION_NUMBER)/' \
	    -e 's/#cmakedefine \(C_ARITH_CODING_SUPPORTED\|D_ARITH_CODING_SUPPORTED\|WITH_SIMD\) 1/#define \1 1/' \
	    -e 's|#cmakedefine RIGHT_SHIFT_IS_UNSIGNED 1|/* #undef RIGHT_SHIFT_IS_UNSIGNED */|' \
	    $< > $@

gen/jconfigint.h: $(SRC)/jconfigint.h.in
	@mkdir -p $(dir $@)
	sed -e 's/@BUILD@/genode/' \
	    -e 's/@HIDDEN@/__attribute__((visibility("hidden")))/' \
	    -e 's/@INLINE@/__inline__ __attribute__((always_inline))/' \
	    -e 's/@THREAD_LOCAL@//' \
	    -e 's/@CMAKE_PROJECT_NAME@/libjpeg-turbo/' -e 's/@VERSION@/$(VERSION)/' \
	    -e 's/@SIZE_T@/8/' \
	    -e 's/#cmakedefine HAVE_BUILTIN_CTZL/#define HAVE_BUILTIN_CTZL/' \
	    -e 's|#cmakedefine HAVE_INTRIN_H|/* #undef HAVE_INTRIN_H */|' \
	    -e 's/#cmakedefine \(C_ARITH_CODING_SUPPORTED\|D_ARITH_CODING_SUPPORTED\|WITH_SIMD\) 1/#define \1 1/' \
	    -e 's/@SIMD_ARCHITECTURE@/ARM64/' \
	    -e 's|#cmakedefine WITH_SIMDE 0|/* #undef WITH_SIMDE */|' \
	    -e 's|#cmakedefine WITH_PROFILE|/* #undef WITH_PROFILE */|' \
	    $< > $@

gen/jversion.h: $(SRC)/jversion.h.in
	@mkdir -p $(dir $@)
	sed -e 's/@COPYRIGHT_YEAR@/1991-2026/' $< > $@

gen/neon-compat.h: jpeg-turbo/simd/arm/neon-compat.h.in
	@mkdir -p $(dir $@)
	sed -e 's/#cmakedefine \(HAVE_VLD1_S16_X3\|HAVE_VLD1_U16_X2\|HAVE_VLD1Q_U8_X4\)/#define \1/' $< > $@

include/%.h: $(SRC)/%.h
	@mkdir -p $(dir $@)
	cp $< $@

$(OBJS): $(GENERATED)

obj/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(INC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

jpeg-turbo.lib.so: $(OBJS)
	$(CC) -shared -Wl,-soname=$@ $(OBJS) -o $@
