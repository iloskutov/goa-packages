/*
 * The samples of the test, made on the host with FFmpeg 8.1:
 *
 *   ffmpeg -f lavfi -i "sine=frequency=440:sample_rate=44100:duration=0.25" -ac 2 \
 *          -c:a flac -frame_size 4096 -fflags +bitexact -flags +bitexact \
 *          -map_metadata -1 -f flac sample.flac
 *   ffmpeg -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=0.1" \
 *          -c:a libopus -b:a 32k -frame_duration 20 -fflags +bitexact \
 *          -flags +bitexact -map_metadata -1 -f ogg sample.opus
 */

.section .rodata

.global flac_sample
.global flac_sample_end
.global opus_sample
.global opus_sample_end

.balign 16
flac_sample:
.incbin "sample.flac"
flac_sample_end:

.balign 16
opus_sample:
.incbin "sample.opus"
opus_sample_end:
