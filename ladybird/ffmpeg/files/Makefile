#
# libavutil, libavcodec, and libswresample of FFmpeg as the shared libraries
# avutil-ladybird.lib.so, avcodec-ladybird.lib.so, and
# swresample-ladybird.lib.so, with the components of Ladybird's vcpkg port
# (feature 'ladybird-components'). FFmpeg's own configure and Makefile build
# them in obj/. Goa provides CC (with the Genode link spec), CPPFLAGS, CFLAGS,
# and CROSS_DEV_PREFIX. The API posix is used only by the test programs that
# configure links.
#
# Left out of Ladybird's components: the decoder libdav1d (AV1) and the
# encoders libopus and libvpx_vp8, which need libraries Genode lacks, and
# Vulkan.
#

# Goa's variables of the command line must not override FFmpeg's config.mak
MAKEOVERRIDES :=
unexport CC CXX CPPFLAGS CFLAGS CXXFLAGS

LIBS := avutil avcodec swresample

DECODERS := vp8 vp9 theora vorbis opus flac mp3float \
            pcm_u8 pcm_s16le pcm_s24le pcm_s32le pcm_f32le pcm_alaw pcm_mulaw

PARSERS := vp8 vp9 av1 mpegaudio

null  :=
space := $(null) $(null)
comma := ,

CONFIGURE_ARGS := --enable-cross-compile --target-os=none --arch=aarch64 \
                  --cc="$(CC)" --ar=$(CROSS_DEV_PREFIX)ar \
                  --nm="$(CROSS_DEV_PREFIX)nm -g" \
                  --ranlib=$(CROSS_DEV_PREFIX)ranlib \
                  --strip=$(CROSS_DEV_PREFIX)strip \
                  --extra-cflags="$(CPPFLAGS) $(CFLAGS)" \
                  --optflags="$(lastword $(filter -O%,$(CFLAGS)))" \
                  --prefix=/ \
                  --enable-shared --disable-static --enable-pic \
                  --enable-pthreads --disable-symver \
                  --enable-runtime-cpudetect --disable-autodetect \
                  --disable-doc --disable-programs \
                  --build-suffix=-ladybird \
                  --disable-everything --disable-network \
                  --disable-avformat --disable-avdevice --disable-avfilter \
                  --disable-swscale --enable-swresample \
                  --enable-decoder=$(subst $(space),$(comma),$(DECODERS)) \
                  --enable-parser=$(subst $(space),$(comma),$(PARSERS))

#
# FFmpeg's Makefile links each library as $(SLIBNAME_WITH_MAJOR) with the
# file name as soname and links the libraries it depends on with LD_LIB.
#
# configure drops the version scripts, because its test links a program whose
# 'main' the script makes local, so SHFLAGS adds them again. They keep the
# exported symbols but lose the version node, so the symbols carry no version.
#
FFMPEG_MAKE := $(MAKE) -C obj \
               SLIBPREF= SLIBSUF=.so \
               SLIBNAME_WITH_MAJOR='$$(SLIBPREF)$$(FULLNAME).lib.so' \
               LD_LIB='-l:%.lib.so' \
               SHFLAGS='-shared -Wl,-soname,$$$$(@F) -Wl,-Bsymbolic -Wl,--version-script,$$(SUBDIR)lib$$(NAME).ver' \
               VERSION_SCRIPT_POSTPROCESS_CMD="sed 's/^LIB[A-Z]*_[0-9]* {/{/'"

all: $(LIBS:%=%-ladybird.lib.so) install/include

obj/ffbuild/config.mak: ffmpeg/configure
	@mkdir -p obj
	cd obj && ../ffmpeg/configure $(CONFIGURE_ARGS)

obj/build.done: obj/ffbuild/config.mak
	$(FFMPEG_MAKE)
	@touch $@

$(LIBS:%=%-ladybird.lib.so): obj/build.done
	cp obj/lib$(@:-ladybird.lib.so=)/$@ $@

install/include: obj/build.done
	$(FFMPEG_MAKE) DESTDIR=$(CURDIR)/install install-headers

.PHONY: all
