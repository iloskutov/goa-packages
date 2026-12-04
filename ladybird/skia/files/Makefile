#
# Skia (CPU raster, Ganesh without a GPU backend) as the shared library
# skia.lib.so. Goa provides CXX, CPPFLAGS, and CXXFLAGS, the latter include the
# Cflags of freetype2.pc.
#
# The sources are those of Skia's GN 'skia' component in the configuration
# described in 'gen_sources.py', the flags those of its GN configs 'skia_public',
# 'skia_private', 'skia_library', and gn/skia/BUILD.gn for an official
# component build.
#

include sources.mk

# defines of the public API, the same in skia.pc
PUBLIC_DEFS := -DSK_RELEASE -DSK_BUILD_FOR_UNIX -DSKIA_DLL -DSKCMS_DLL \
               -DSK_R32_SHIFT=16 -DSK_CODEC_DECODES_BMP -DSK_CODEC_DECODES_WBMP \
               -DSK_ENABLE_PRECOMPILE -DSK_GANESH -DSK_DISABLE_TRACING \
               -DSK_TYPEFACE_FACTORY_FREETYPE \
               -DSK_FONTMGR_FREETYPE_EMPTY_AVAILABLE

DEFS := $(PUBLIC_DEFS) -DNDEBUG -DSKIA_IMPLEMENTATION=1 \
        -DSKCMS_IMPLEMENTATION=1 -DSKCMS_DISABLE_HSW -DSKCMS_DISABLE_SKX \
        -DSK_GAMMA_APPLY_TO_A8

SKIA_CXXFLAGS := -std=c++20 -O3 -fno-exceptions -fno-rtti -fstrict-aliasing \
                 -fvisibility=hidden -fvisibility-inlines-hidden \
                 -ffunction-sections -fdata-sections

# arm_neon.h of the tool chain warns about each use of a 64-bit lane (int64_t
# is 'long long' for Genode), Skia uses clang's [[clang::reinitializes]], GCC
# notes an ABI change of GCC 10 for each function passing a std::pair by value
SKIA_CXXFLAGS += -Wno-narrowing -Wno-attributes -Wno-psabi

INC := -Iskia

OBJS := $(addprefix obj/,$(addsuffix .o,$(basename $(SKIA_SRC))))

all: skia.lib.so skia.pc

obj/%.o: skia/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(INC) $(DEFS) $(CPPFLAGS) $(CXXFLAGS) $(SKIA_CXXFLAGS) -c $< -o $@

obj/%.o: skia/%.cc
	@mkdir -p $(dir $@)
	$(CXX) $(INC) $(DEFS) $(CPPFLAGS) $(CXXFLAGS) $(SKIA_CXXFLAGS) -c $< -o $@

skia.lib.so: $(OBJS)
	$(file >obj/skia.rsp,$(OBJS))
	$(CXX) -shared -Wl,-soname=$@ -Wl,--gc-sections @obj/skia.rsp -o $@

skia.pc: skia.pc.in
	sed 's/@DEFS@/$(PUBLIC_DEFS)/' $< > $@

#
# The API: the content of Skia's 'include/' (without the GPU backends and the
# ports of other platforms) and the skcms header the public headers include
#
API_DIRS := android codec config core effects encode gpu gpu/ganesh \
            gpu/ganesh/mock pathops private private/base private/chromium \
            private/gpu private/gpu/ganesh sksl utils

API_FILES := $(filter-out %/GrD3DTypesMinimal.h, \
                 $(foreach D,$(API_DIRS),$(wildcard skia/include/$D/*.h))) \
             skia/include/ports/SkFontMgr_empty.h \
             skia/include/ports/SkFontScanner_FreeType.h \
             skia/include/docs/SkMultiPictureDocument.h

install: skia.lib.so
	rm -rf install
	for f in $(API_FILES:skia/%=%); do \
		mkdir -p install/$$(dirname $$f); cp skia/$$f install/$$f; done
	mkdir -p install/include/modules/skcms/src
	cp skia/modules/skcms/skcms.h install/include/modules/skcms/
	cp skia/modules/skcms/src/skcms_public.h install/include/modules/skcms/src/

.PHONY: all install
