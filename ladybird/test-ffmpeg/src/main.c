/*
 * \brief  Test of FFmpeg (libavcodec, libavutil, libswresample) on Genode
 * \date   2026-11-29
 *
 * Versions and configuration, the decoders Ladybird uses, decoding of FLAC
 * and Opus, a threaded VP9 decoder, and resampling
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/cpu.h>
#include <libavutil/md5.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>

/* the samples, made on the host with FFmpeg 8.1 (see 'samples.S') */
extern unsigned char const flac_sample[], flac_sample_end[];
extern unsigned char const opus_sample[], opus_sample_end[];

static int failed;

static void check(int ok, char const *what)
{
	printf("%s: %s\n", ok ? "ok" : "FAILED", what);
	if (!ok) failed = 1;
}


static AVCodecContext *open_decoder(enum AVCodecID id, uint8_t const *extradata,
                                    int extradata_size, int threads)
{
	AVCodec const *codec = avcodec_find_decoder(id);
	if (!codec) return NULL;

	AVCodecContext *ctx = avcodec_alloc_context3(codec);
	if (!ctx) return NULL;

	if (extradata_size) {
		ctx->extradata = av_mallocz(extradata_size + AV_INPUT_BUFFER_PADDING_SIZE);
		memcpy(ctx->extradata, extradata, extradata_size);
		ctx->extradata_size = extradata_size;
	}
	ctx->thread_count = threads;

	int ret = avcodec_open2(ctx, codec, NULL);
	if (ret < 0) {
		printf("avcodec_open2(%s): %s\n", codec->name, av_err2str(ret));
		avcodec_free_context(&ctx);
	}
	return ctx;
}


typedef void (*Frame_fn)(AVFrame const *, void *);

/* send one packet (NULL flushes) and hand every frame to 'fn' */
static int decode(AVCodecContext *ctx, uint8_t const *data, int size,
                  Frame_fn fn, void *arg)
{
	AVPacket *pkt   = av_packet_alloc();
	AVFrame  *frame = av_frame_alloc();
	int ret = 0;

	if (data) {
		av_new_packet(pkt, size);
		memcpy(pkt->data, data, size);
	}
	ret = avcodec_send_packet(ctx, data ? pkt : NULL);
	if (ret < 0) {
		printf("avcodec_send_packet: %s\n", av_err2str(ret));
		goto out;
	}
	for (;;) {
		ret = avcodec_receive_frame(ctx, frame);
		if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) { ret = 0; break; }
		if (ret < 0) {
			printf("avcodec_receive_frame: %s\n", av_err2str(ret));
			break;
		}
		fn(frame, arg);
		av_frame_unref(frame);
	}
out:
	av_frame_free(&frame);
	av_packet_free(&pkt);
	return ret;
}


/*
 * FLAC: the sample is "fLaC", the metadata blocks (STREAMINFO first, with the
 * MD5 of the decoded samples), and the frames, which go as one packet
 */

struct Flac_state { struct AVMD5 *md5; int samples; int channels; int format; };

static void flac_frame(AVFrame const *frame, void *arg)
{
	struct Flac_state *s = arg;
	s->samples  += frame->nb_samples;
	s->channels  = frame->ch_layout.nb_channels;
	s->format    = frame->format;

	/* the MD5 of STREAMINFO covers the interleaved little-endian samples */
	av_md5_update(s->md5, frame->data[0],
	              frame->nb_samples * frame->ch_layout.nb_channels * 2);
}

static void test_flac(void)
{
	uint8_t const *p   = flac_sample;
	uint8_t const *end = flac_sample_end;

	check(memcmp(p, "fLaC", 4) == 0, "FLAC sample starts with fLaC");
	p += 4;

	uint8_t const *streaminfo = p + 4;
	for (int last = 0; !last; ) {
		last = p[0] & 0x80;
		p += 4 + ((p[1] << 16) | (p[2] << 8) | p[3]);
	}

	AVCodecContext *ctx = open_decoder(AV_CODEC_ID_FLAC, streaminfo, 34, 1);
	check(ctx != NULL, "open FLAC decoder");
	if (!ctx) return;

	struct Flac_state s = { av_md5_alloc(), 0, 0, 0 };
	av_md5_init(s.md5);

	decode(ctx, p, (int)(end - p), flac_frame, &s);
	decode(ctx, NULL, 0, flac_frame, &s);

	uint8_t digest[16];
	av_md5_final(s.md5, digest);
	av_free(s.md5);

	printf("FLAC: %d samples, %d channels, format %s, sample rate %d\n",
	       s.samples, s.channels, av_get_sample_fmt_name(s.format), ctx->sample_rate);
	check(s.samples == 11025 && s.channels == 2 && s.format == AV_SAMPLE_FMT_S16,
	      "FLAC decodes 11025 stereo s16 samples");
	check(memcmp(digest, streaminfo + 18, 16) == 0,
	      "FLAC samples match the MD5 of STREAMINFO");

	avcodec_free_context(&ctx);
}


/*
 * Opus: the sample is an Ogg stream with OpusHead, OpusTags, and 6 audio
 * packets of 20 ms. The decoder drops the pre-skip of OpusHead.
 */

struct Opus_state { int samples; double energy; };

static void opus_frame(AVFrame const *frame, void *arg)
{
	struct Opus_state *s = arg;
	float const *samples = (float const *)frame->extended_data[0];

	for (int i = 0; i < frame->nb_samples; i++)
		s->energy += samples[i] * samples[i];
	s->samples += frame->nb_samples;
}

static void test_opus(void)
{
	static uint8_t packet[64*1024];
	int packet_size = 0, packets = 0, pre_skip = 0;

	AVCodecContext *ctx = NULL;
	struct Opus_state s = { 0, 0 };

	for (uint8_t const *p = opus_sample; p + 27 <= opus_sample_end; ) {
		if (memcmp(p, "OggS", 4) != 0) { check(0, "Ogg page"); break; }

		int segments = p[26];
		uint8_t const *lacing = p + 27;
		uint8_t const *data   = lacing + segments;

		for (int i = 0; i < segments; i++) {
			memcpy(packet + packet_size, data, lacing[i]);
			packet_size += lacing[i];
			data        += lacing[i];
			if (lacing[i] == 255)
				continue;

			if (packets == 0) {
				pre_skip = packet[10] | (packet[11] << 8);
				ctx = open_decoder(AV_CODEC_ID_OPUS, packet, packet_size, 1);
			}
			else if (packets > 1 && ctx)
				decode(ctx, packet, packet_size, opus_frame, &s);

			packets++;
			packet_size = 0;
		}
		p = data;
	}
	check(ctx != NULL, "open Opus decoder with OpusHead");
	if (!ctx) return;

	decode(ctx, NULL, 0, opus_frame, &s);

	/* the lavfi sine source has the amplitude 1/8, its rms is 0.088 */
	double rms = s.samples ? sqrt(s.energy / s.samples) : 0;

	printf("Opus: %d packets, pre-skip %d, %d samples, %d channels, sample rate %d, rms %.3f\n",
	       packets - 2, pre_skip, s.samples, ctx->ch_layout.nb_channels,
	       ctx->sample_rate, rms);
	check(packets - 2 == 6 && s.samples == 6*960 - pre_skip,
	      "Opus decodes 6 packets of 960 samples minus the pre-skip");
	check(rms > 0.06 && rms < 0.11, "Opus output has the energy of the sine");

	avcodec_free_context(&ctx);
}


/* VP9 with frame threads, which starts the decoder's threads */
static void test_vp9_threads(void)
{
	AVCodecContext *ctx = open_decoder(AV_CODEC_ID_VP9, NULL, 0, 4);
	check(ctx != NULL, "open VP9 decoder with 4 threads");
	if (!ctx) return;

	int64_t threads = 0;
	av_opt_get_int(ctx, "threads", 0, &threads);
	printf("VP9: threads %d, active_thread_type %d\n", (int)threads,
	       ctx->active_thread_type);
	avcodec_free_context(&ctx);
	check(ctx == NULL, "close VP9 decoder");
}


/* 0.1 s of a stereo s16 sine at 44.1 kHz to planar float at 48 kHz */
static void test_swr(void)
{
	enum { IN_RATE = 44100, OUT_RATE = 48000, IN_SAMPLES = 4410 };

	AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
	SwrContext *swr = NULL;

	int ret = swr_alloc_set_opts2(&swr, &stereo, AV_SAMPLE_FMT_FLTP, OUT_RATE,
	                              &stereo, AV_SAMPLE_FMT_S16, IN_RATE, 0, NULL);
	check(ret >= 0 && swr_init(swr) >= 0, "swr_alloc_set_opts2 and swr_init");

	static int16_t in[IN_SAMPLES*2];
	for (int i = 0; i < IN_SAMPLES; i++) {
		int16_t v = (int16_t)(8000.0 * sin(2*3.14159265358979 * 1000 * i / IN_RATE));
		in[2*i] = in[2*i + 1] = v;
	}

	static float left[8192], right[8192];
	int total = 0;
	double energy = 0;

	uint8_t const *in_planes[] = { (uint8_t const *)in };
	for (int pass = 0; pass < 2; pass++) {
		uint8_t *out_planes[] = { (uint8_t *)(left + total), (uint8_t *)(right + total) };
		int n = swr_convert(swr, out_planes, 8192 - total,
		                    pass == 0 ? in_planes : NULL, pass == 0 ? IN_SAMPLES : 0);
		if (n < 0) { check(0, "swr_convert"); break; }
		printf("swr_convert pass %d: %d samples\n", pass, n);
		total += n;
	}
	for (int i = 0; i < total; i++)
		energy += left[i] * left[i];

	double rms = total ? sqrt(energy / total) : 0;
	printf("swr: %d samples in at %d Hz, %d samples out at %d Hz, rms %.4f\n",
	       IN_SAMPLES, IN_RATE, total, OUT_RATE, rms);
	check(total == IN_SAMPLES * OUT_RATE / IN_RATE, "swr_convert yields 4800 samples");
	check(rms > 0.16 && rms < 0.18, "resampled sine keeps its rms (0.1726)");

	swr_free(&swr);
}


int main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	av_log_set_level(AV_LOG_ERROR);

	unsigned v = avcodec_version();
	printf("avcodec_version: %u.%u.%u\n", v >> 16, (v >> 8) & 0xff, v & 0xff);
	v = avutil_version();
	printf("avutil_version: %u.%u.%u\n", v >> 16, (v >> 8) & 0xff, v & 0xff);
	v = swresample_version();
	printf("swresample_version: %u.%u.%u\n", v >> 16, (v >> 8) & 0xff, v & 0xff);
	printf("avcodec_configuration: %s\n", avcodec_configuration());
	printf("cpu flags: 0x%x\n", av_get_cpu_flags());

	static char const * const decoders[] = {
		"vp8", "vp9", "theora", "vorbis", "opus", "flac", "mp3float",
		"pcm_s16le", "pcm_f32le", "pcm_mulaw" };
	for (unsigned i = 0; i < sizeof(decoders)/sizeof(decoders[0]); i++) {
		char what[64];
		snprintf(what, sizeof(what), "decoder %s", decoders[i]);
		check(avcodec_find_decoder_by_name(decoders[i]) != NULL, what);
	}
	check(avcodec_find_decoder(AV_CODEC_ID_AV1) == NULL, "no AV1 decoder (no dav1d)");

	test_flac();
	test_opus();
	test_vp9_threads();
	test_swr();

	printf("test-ffmpeg %s\n", failed ? "failed" : "succeeded");
	return failed;
}
