/*
 * \brief  Virtio sound device: PCM playback into Genode's Play sessions
 * \author Ivan Loskutov
 * \date   2026-11-18
 *
 * One output stream: S16, 44.1 or 48 kHz, mono or stereo, played into the
 * Play sessions "left" and "right" (for the record_play_mixer). The tx
 * buffers are played at the pace of their duration, in pieces of 10 ms, and
 * returned to the guest when handed to the Play sessions. No jacks, no
 * controls, one channel map (FL, FR).
 *
 * The microphone is left out, not designed out: the device has all four
 * queues of the spec and a table of streams with a direction each, and the
 * PCM commands are the same for both directions. Capture is one more
 * stream and a Record session behind the rx queue.
 */

/*
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _VIRTIO_SOUND_H_
#define _VIRTIO_SOUND_H_

#include <play_session/connection.h>
#include <timer_session/connection.h>
#include <util/fifo.h>

#include <virtio_chain_queue.h>

namespace Vmm { class Virtio_sound; }


class Vmm::Virtio_sound : public Virtio_device<Virtio_chain_queue, 4>
{
	private:

		enum Queue { CONTROL, EVENT, TX, RX };

		enum Code : uint32_t {
			R_JACK_INFO = 1, R_JACK_REMAP,
			R_PCM_INFO = 0x100, R_PCM_SET_PARAMS, R_PCM_PREPARE, R_PCM_RELEASE,
			R_PCM_START, R_PCM_STOP,
			R_CHMAP_INFO = 0x200,
			S_OK = 0x8000, S_BAD_MSG, S_NOT_SUPP, S_IO_ERR,
		};

		enum {
			FMT_S16 = 5, RATE_44100 = 6, RATE_48000 = 7,
			DIRECTION_OUTPUT = 0, DIRECTION_INPUT = 1,
			CHMAP_FL = 3, CHMAP_FR = 4,
			MAX_CHANNELS = 2,
			PIECE_US = 10*1000,  /* duration of one Play submission */
			MAX_PIECE_FRAMES = 480,
			MAX_TX_BYTES = 256*1024,  /* of a buffer, more is not played */
			LEAD_US = 50*1000,  /* a piece may be late by this much */

			/*
			 * A longer delay is not caught up: Linux' virtio_snd takes all
			 * buffers of a stream returned at once (4 of 23 ms with
			 * PulseAudio) as none and never sends one again
			 */
			MAX_LAG_US = LEAD_US,
			CLEAR_US = 500*1000,  /* after the end of a playback */
		};

		struct Query    { uint32_t code, start_id, count, size; };
		struct Pcm_hdr  { uint32_t code, stream_id; };
		struct Set_params {
			uint32_t code, stream_id, buffer_bytes, period_bytes, features;
			uint8_t  channels, format, rate, pad;
		};
		struct Pcm_info {
			uint32_t hda_fn_nid, features;
			uint64_t formats, rates;
			uint8_t  direction, channels_min, channels_max, pad[5];
		};
		struct Chmap_info {
			uint32_t hda_fn_nid;
			uint8_t  direction, channels, positions[18];
		};
		struct Pcm_status { uint32_t status, latency_bytes; };

		/* the streams, by id; one for now, the output */
		struct Stream
		{
			unsigned direction;
			bool     prepared { false };
			bool     running  { false };
			unsigned channels { 2 };
			unsigned rate     { 48000 };
		} _streams[1] { { DIRECTION_OUTPUT } };

		/* a tx buffer of the guest: its PCM data and its status field */
		struct Tx_buffer : Fifo<Tx_buffer>::Element
		{
			Virtio_chain_queue::Index head;
			int16_t const *frames      { nullptr };  /* interleaved */
			unsigned       channels    { 0 };        /* when it was queued */
			unsigned       num_frames  { 0 };
			unsigned       played      { 0 };
			size_t         size        { 0 };        /* of 'frames' */
			Pcm_status    *status      { nullptr };

			Tx_buffer(Virtio_chain_queue::Index head) : head(head) { }

			Tx_buffer(Tx_buffer const &) = delete;
			Tx_buffer &operator = (Tx_buffer const &) = delete;
		};

		Env  &_env;
		Heap &_heap;

		Fifo<Tx_buffer> _tx { };

		Constructible<Play::Connection> _play[MAX_CHANNELS] { };
		Play::Time_window               _time_window { };

		Timer::Connection _timer { _env };

		Cpu::Signal_handler<Virtio_sound> _timer_handler;

		bool _timer_running { false };

		/* the samples of one piece, per channel */
		float _piece[MAX_CHANNELS][MAX_PIECE_FRAMES] { };

		/* when the next piece is due, 0 at the start of a playback */
		uint64_t _due_us { 0 };

		/* when the last piece ends */
		uint64_t _end_us { 0 };

		/* config space: jacks, streams, chmaps */
		struct Config_area : Mmio_register
		{
			Register read(Address_range &range, Cpu &) override
			{
				switch (range.start()) {
				case 0x0: return 0;  /* jacks */
				case 0x4: return 1;  /* streams */
				case 0x8: return 1;  /* chmaps */
				default:  return 0;
				}
			}

			void write(Address_range &, Cpu &, Register) override { }

			Config_area(Virtio_sound &dev)
			: Mmio_register("SndConfigArea", Mmio_register::RW, 0x100, 12,
			                dev.registers()) { }
		} _config_area { *this };

		/*
		 * Requests
		 */

		/* gather the device-readable bytes of a chain into 'dst' */
		size_t _read(unsigned q, Virtio_chain_queue::Index head, void *dst, size_t max)
		{
			size_t off = 0;
			_queue[q]->for_each_buffer(head, [&] (Byte_range_ptr const &b, bool write) {
				if (write || off >= max) return;
				size_t const n = min(b.num_bytes, max - off);
				memcpy((char *)dst + off, b.start, n);
				off += n;
			});
			return off;
		}

		/* write 'size' bytes into the device-writable buffers of a chain */
		size_t _write(unsigned q, Virtio_chain_queue::Index head, void const *src, size_t size)
		{
			size_t off = 0;
			_queue[q]->for_each_buffer(head, [&] (Byte_range_ptr const &b, bool write) {
				if (!write || off >= size) return;
				size_t const n = min(b.num_bytes, size - off);
				memcpy(b.start, (char const *)src + off, n);
				off += n;
			});
			return off;
		}

		Stream *_stream(uint32_t id) {
			return id < sizeof(_streams)/sizeof(_streams[0]) ? &_streams[id] : nullptr; }

		uint32_t _set_params(Set_params const &p)
		{
			Stream *s = _stream(p.stream_id);
			if (!s) return S_BAD_MSG;
			if (p.format != FMT_S16 || p.channels < 1 || p.channels > MAX_CHANNELS
			 || (p.rate != RATE_44100 && p.rate != RATE_48000))
				return S_NOT_SUPP;
			s->channels = p.channels;
			s->rate     = p.rate == RATE_44100 ? 44100 : 48000;
			return S_OK;
		}

		void _control(Virtio_chain_queue::Index head)
		{
			union {
				Query      query;
				Pcm_hdr    pcm;
				Set_params params;
				char       bytes[64];
			} req { };
			size_t const len = _read(CONTROL, head, &req, sizeof(req));

			char     resp[sizeof(uint32_t) + 4*sizeof(Pcm_info)] { };
			uint32_t status = S_BAD_MSG;
			size_t   size   = sizeof(uint32_t);

			auto query = [&] (unsigned available, size_t item, auto const &fill) {
				if (len < sizeof(Query) || req.query.size < item
				 || (uint64_t)req.query.start_id + req.query.count > available
				 || (uint64_t)req.query.count * req.query.size > sizeof(resp) - sizeof(uint32_t))
					return;
				for (unsigned i = 0; i < req.query.count; i++)
					fill(req.query.start_id + i, resp + sizeof(uint32_t) + i * req.query.size);
				status = S_OK;
				size  += req.query.count * req.query.size;
			};

			uint32_t const code = len >= sizeof(uint32_t) ? req.query.code : 0;
			switch (code) {
			case R_JACK_INFO:
				query(0, 1, [] (unsigned, char *) { });
				break;
			case R_PCM_INFO:
				query(1, sizeof(Pcm_info), [&] (unsigned id, char *dst) {
					Pcm_info info { };
					info.formats      = 1ull << FMT_S16;
					info.rates        = (1ull << RATE_44100) | (1ull << RATE_48000);
					info.direction    = (uint8_t)_streams[id].direction;
					info.channels_min = 1;
					info.channels_max = MAX_CHANNELS;
					memcpy(dst, &info, sizeof(info));
				});
				break;
			case R_CHMAP_INFO:
				query(1, sizeof(Chmap_info), [&] (unsigned, char *dst) {
					Chmap_info info { };
					info.direction    = DIRECTION_OUTPUT;
					info.channels     = 2;
					info.positions[0] = CHMAP_FL;
					info.positions[1] = CHMAP_FR;
					memcpy(dst, &info, sizeof(info));
				});
				break;
			case R_PCM_SET_PARAMS:
				if (len >= sizeof(Set_params)) status = _set_params(req.params);
				break;
			case R_PCM_PREPARE:
			case R_PCM_RELEASE:
			case R_PCM_START:
			case R_PCM_STOP:
				if (len >= sizeof(Pcm_hdr) && _stream(req.pcm.stream_id)) {
					_pcm(*_stream(req.pcm.stream_id), code);
					status = S_OK;
				}
				break;
			default:
				status = S_NOT_SUPP;
			}

			memcpy(resp, &status, sizeof(status));
			size_t const written = _write(CONTROL, head, resp, size);
			_queue[CONTROL]->complete(head, written);
		}

		void _pcm(Stream &s, uint32_t code)
		{
			switch (code) {
			case R_PCM_PREPARE: s.prepared = true; break;
			case R_PCM_START:   s.running  = true; _kick(); break;
			case R_PCM_STOP:    s.running  = false; _halt(); break;
			case R_PCM_RELEASE:
				s.running = false; s.prepared = false;
				_halt();
				while (Tx_buffer *b = _take())
					_complete(*b);
				if (_queue[TX].constructed() && _queue[TX]->inject_irq())
					_buffer_notification();
				break;
			}
		}

		/*
		 * Playback
		 */

		Tx_buffer *_take()
		{
			Tx_buffer *b = nullptr;
			_tx.dequeue([&] (Tx_buffer &t) { b = &t; });
			return b;
		}

		void _complete(Tx_buffer &b)
		{
			if (b.status) *b.status = { S_OK, 0 };
			_queue[TX]->complete(b.head, sizeof(Pcm_status));
			if (b.frames) _heap.free((void *)b.frames, b.size);
			destroy(_heap, &b);
		}

		void _tx_notify()
		{
			_queue[TX]->for_each_new([&] (Virtio_chain_queue::Index head) {

				Tx_buffer &b = *new (_heap) Tx_buffer(head);

				/* the first 4 readable bytes are the header (stream id) */
				size_t total = 0, skip = sizeof(uint32_t);
				_queue[TX]->for_each_buffer(head, [&] (Byte_range_ptr const &r, bool write) {
					if (write) {
						if (r.num_bytes >= sizeof(Pcm_status))
							b.status = (Pcm_status *)r.start;
						return;
					}
					size_t const s = min(skip, r.num_bytes);
					skip  -= s;
					total += r.num_bytes - s;
				});

				b.channels = _streams[0].channels;

				unsigned const frame = b.channels * 2;
				b.num_frames = (unsigned)(min(total, (size_t)MAX_TX_BYTES) / frame);
				if (b.num_frames) {
					char *dst = (char *)_heap.alloc(b.num_frames * frame);
					size_t off = 0; skip = sizeof(uint32_t);
					_queue[TX]->for_each_buffer(head, [&] (Byte_range_ptr const &r, bool write) {
						if (write) return;
						size_t const s = min(skip, r.num_bytes);
						skip -= s;
						size_t const n = min(r.num_bytes - s, b.num_frames * frame - off);
						memcpy(dst + off, r.start + s, n);
						off += n;
					});
					b.frames = (int16_t const *)dst;
					b.size   = b.num_frames * frame;
				}
				_tx.enqueue(b);
			});
			_kick();
		}

		void _kick()
		{
			if (_streams[0].running && !_timer_running && !_tx.empty()) {
				_timer_running = true;
				_play_piece();
			}
		}

		void _halt()
		{
			_timer_running = false;
			_due_us        = 0;
			for (auto &p : _play)
				if (p.constructed()) p->stop();
			_time_window = { };

			/* replaces a pending one-shot, the last pieces are to be played yet */
			uint64_t const now_us = _timer.elapsed_us();
			_timer.trigger_once(max(_end_us, now_us) + CLEAR_US - now_us);
		}

		/*
		 * The mixer's clock wraps after 4 seconds: it would play the last
		 * pieces again and again as long as they are there
		 */
		void _clear()
		{
			for (auto &p : _play)
				if (p.constructed())
					for (unsigned i = 0; i < Play::Session::Shared_buffer::NUM_SLOTS; i++)
						p->enqueue({ }, [] (auto &) { });
		}

		/*
		 * Move up to 'max' frames of the head buffer to '_piece' at 'at',
		 * return the buffer to the guest when used up
		 */
		unsigned _gather(Tx_buffer &b, unsigned at, unsigned max)
		{
			unsigned const channels = b.channels;
			unsigned const n        = min(max, b.num_frames - b.played);

			for (unsigned c = 0; c < MAX_CHANNELS; c++) {
				unsigned const src = channels == 1 ? 0 : c;
				for (unsigned i = 0; i < n; i++)
					_piece[c][at + i] =
						float(b.frames[(b.played + i) * channels + src]) / 32768.0f;
			}

			b.played += n;
			if (b.played >= b.num_frames) {
				_tx.remove(b);
				_complete(b);
			}
			return n;
		}

		/* play the next PIECE_US of the tx buffers, arm the timer for its time */
		void _play_piece()
		{
			Stream const &s = _streams[0];

			if (_tx.empty() || !s.running) {
				_halt();
				return;
			}

			if (!_play[0].constructed()) {
				_play[0].construct(_env, "left");
				_play[1].construct(_env, "right");
			}

			/*
			 * All pieces have the same length, whatever the size of the guest's
			 * buffers, silence fills up the last one
			 */
			unsigned const frames = s.rate / (1000*1000 / PIECE_US);

			bool     completed = false;
			unsigned n         = 0;
			while (n < frames && !_tx.empty())
				_tx.head([&] (Tx_buffer &b) {
					completed |= b.num_frames - b.played <= frames - n;
					n += _gather(b, n, frames - n); });

			for (unsigned c = 0; c < MAX_CHANNELS; c++)
				for (unsigned i = n; i < frames; i++)
					_piece[c][i] = 0.0f;

			auto samples = [&] (unsigned channel, auto &submit) {
				for (unsigned i = 0; i < frames; i++)
					submit(_piece[channel][i]); };

			uint64_t const now_us = _timer.elapsed_us();
			if (!_due_us || _due_us + MAX_LAG_US < now_us) {
				_due_us      = now_us;
				_time_window = { };
			}

			/*
			 * The time windows follow each other without the mixer's estimate
			 * of the period, which stretches the sound after a late piece. The
			 * mixer is called for each piece nevertheless, as this wakes up
			 * the clients that record. The first call tells the mixer's time:
			 * the mixer adds a delay that it derives from the duration, none
			 * for 1 us.
			 */
			bool const first = _time_window.start == _time_window.end;

			Play::Time_window const scheduled =
				_play[0]->call<Play::Session::Rpc_schedule>(
					_time_window, Play::Duration { first ? 1u : unsigned(PIECE_US) },
					Play::Num_samples { frames });

			/* a new playback does not overlap the end of the one before */
			if (first)
				_end_us = max(_end_us, now_us + LEAD_US);

			_time_window.start = first ? scheduled.start + unsigned(_end_us - now_us)
			                           : _time_window.end;
			_time_window.end   = _time_window.start + PIECE_US;
			_end_us           += PIECE_US;

			for (unsigned c = 0; c < MAX_CHANNELS; c++)
				_play[c]->enqueue(_time_window, [&] (auto &submit) { samples(c, submit); });

			if (completed && _queue[TX]->inject_irq())
				_buffer_notification();

			/*
			 * The time counts from the start: a wakeup is always a bit late,
			 * these delays must not add up, the sound would play too slowly
			 */
			_due_us += PIECE_US;
			_timer.trigger_once(_due_us > now_us ? _due_us - now_us : 1);
		}

		void _handle_timer()
		{
			Genode::Mutex::Guard guard(_mutex);
			if (_timer_running)
				_play_piece();
			else
				_clear();
		}

		void _notify(unsigned q) override
		{
			switch (q) {
			case CONTROL:
				_queue[CONTROL]->for_each_new([&] (Virtio_chain_queue::Index head) {
					_control(head); });
				if (_queue[CONTROL]->inject_irq())
					_buffer_notification();
				break;
			case TX:
				_tx_notify();
				break;
			default:
				/* event: no events; rx: no input stream */
				break;
			}
		}

		enum Device_id { SOUND = 25 };

	public:

		Virtio_sound(const char * const  name,
		             const uint64_t      addr,
		             const uint64_t      size,
		             unsigned            irq,
		             Cpu                &cpu,
		             Space              &bus,
		             Ram                &ram,
		             Virtio_device_list &list,
		             Env                &env,
		             Heap               &heap)
		:
			Virtio_device<Virtio_chain_queue, 4>(name, addr, size, irq, cpu,
			                                     bus, ram, list, SOUND),
			_env(env), _heap(heap),
			_timer_handler(cpu, env.ep(), *this, &Virtio_sound::_handle_timer)
		{
			_timer.sigh(_timer_handler);
		}
};

#endif /* _VIRTIO_SOUND_H_ */
