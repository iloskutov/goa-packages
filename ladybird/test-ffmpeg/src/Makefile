#
# Test of FFmpeg: decoders, FLAC and Opus decoding, resampling
#

FFMPEG_CFLAGS := $(shell pkg-config --cflags libavcodec-ladybird libavutil-ladybird libswresample-ladybird)
FFMPEG_LIBS   := $(shell pkg-config --libs libavcodec-ladybird libavutil-ladybird libswresample-ladybird)

all: test-ffmpeg

test-ffmpeg: main.c samples.S sample.flac sample.opus
	$(CC) $(CPPFLAGS) $(CFLAGS) $(FFMPEG_CFLAGS) main.c samples.S $(FFMPEG_LIBS) -o $@
