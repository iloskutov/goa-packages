/*
 * \brief  Video decoder as virtio-media device
 * \author Ivan Loskutov
 * \date   2026-12-28
 */

/*
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#include <cpu/cache.h>

#include <virtio_media.h>

using namespace Genode;
using namespace Vmm;

namespace Protocol = Virtio_media_protocol;

using V4l2::fourcc;

static constexpr uint32_t NV12 = fourcc("NV12"),  /* both planes in one buffer */
                          NM12 = fourcc("NM12");  /* a buffer per plane */

struct Coded_format { uint32_t fourcc; Vdec_session::Session::Codec codec; };

static constexpr Coded_format coded_formats[] = {
	{ fourcc("H264"), Vdec_session::Session::Codec::H264 },
	{ fourcc("HEVC"), Vdec_session::Session::Codec::HEVC },
	{ fourcc("VP80"), Vdec_session::Session::Codec::VP8  },
	{ fourcc("VP90"), Vdec_session::Session::Codec::VP9  },
};


static size_t page_round(size_t size) { return (size + 4095) & ~size_t(4095); }


/*
 * Session of the Vdec service
 *
 * The regular connection would stop the VMM if the service has no decoder
 * left, which the guest can provoke.
 */
struct Virtio_media::Decoder : Connection_base
{
	Env::Session_result const _session;

	static Env::Session_result _open(Env &env, Parent::Client::Id id, char const *label)
	{
		String<128> const args("label=\"", label, "\", "
		                       "ram_quota=", (size_t)Vdec::RAM_QUOTA, ", "
		                       "cap_quota=", (unsigned)Vdec::CAP_QUOTA);

		return env.try_session(Vdec::service_name(), id, args.string(), Affinity());
	}

	Constructible<Vdec_session::Session_client> client { };

	Decoder(Env &env, char const *label)
	:
		Connection_base(env),
		_session(_open(env, _id_space_element.id(), label))
	{
		_session.with_result(
			[&] (Session_capability cap) { client.construct(static_cap_cast<Vdec>(cap)); },
			[&] (Session_error)          { });
	}

	~Decoder() { if (client.constructed()) _env.close(_id_space_element.id()); }
};


/*
 * Writes a plane into memory of several ranges, from the start on
 */
struct Plane_writer
{
	Shared_buffers::Range const *ranges;

	unsigned count;
	size_t   off { 0 };   /* in the first range */

	/* false at the end of the memory */
	bool _advance(size_t n, auto const &fn)
	{
		while (n) {
			if (!count) return false;

			size_t const chunk = min(n, ranges->size - off);
			fn(ranges->start + off, chunk);
			n   -= chunk;
			off += chunk;
			if (off == ranges->size) { ranges++; count--; off = 0; }
		}
		return true;
	}

	bool write(char const *src, size_t n)
	{
		return _advance(n, [&] (char *dst, size_t chunk) {
			memcpy(dst, src, chunk);
			src += chunk; });
	}

	bool skip(size_t n) { return _advance(n, [] (char *, size_t) { }); }

	bool write_rows(char const *src, size_t src_stride, size_t bytes, size_t stride, size_t rows)
	{
		for (; rows; rows--, src += src_stride)
			if (!write(src, bytes) || !skip(stride - bytes))
				return false;
		return true;
	}
};


/***********
 ** Frame **
 ***********/

Virtio_media::Frame::Frame(Env &env, size_t luma_size, size_t chroma_size)
:
	luma(env.ram(), env.rm(), luma_size), chroma(env.ram(), env.rm(), chroma_size)
{
	/* the CPU only reads it: no line gets dirty any more */
	cache_clean_invalidate_data((addr_t)luma.local_addr<void>(),   luma.size());
	cache_clean_invalidate_data((addr_t)chroma.local_addr<void>(), chroma.size());
}


void Virtio_media::Frame::invalidate()
{
	cache_invalidate_data((addr_t)luma.local_addr<void>(),   luma.size());
	cache_invalidate_data((addr_t)chroma.local_addr<void>(), chroma.size());
}


/*************
 ** Session **
 *************/

struct Virtio_media::Session : Genode::Noncopyable
{
	Virtio_media  &dev;
	uint32_t const id;

	Constructible<Decoder> decoder { };

	Vdec &vdec() { return *decoder->client; }

	Coded_format coded      { coded_formats[0] };
	uint32_t     input_size { MIN_INPUT_SIZE };

	/* the size is the one of the stream once its header is parsed */
	uint32_t frame_format { NV12 }, width { 320 }, height { 240 };

	/* the client's, returned for both queues */
	uint32_t colorspace   { 0 };
	uint8_t  ycbcr_enc    { 0 }, quantization { 0 }, xfer_func { 0 };

	Buffer_queue out { .type = V4l2::TYPE_OUTPUT_MPLANE  };
	Buffer_queue cap { .type = V4l2::TYPE_CAPTURE_MPLANE };

	Constructible<Frame> frames[MAX_FRAMES] { };
	unsigned             num_frames { 0 };
	Indices              ready      { };     /* decoded frames in display order */
	Vdec::Event          format     { };

	bool have_format { false };
	bool fitting     { true  };   /* the CAPTURE buffers fit the format */
	bool flushing    { false };
	bool failed      { false };

	/* V4L2_DEC_CMD_STOP: the decoder drains after 'before_stop' more inputs */
	bool     stopped     { false };
	unsigned before_stop { 0 };
	bool     draining    { false };
	bool     eos         { false };   /* all frames are in 'ready' */

	unsigned inputs   { 0 };          /* given to the decoder since its start or flush */
	uint32_t sequence { 0 };

	bool source_change_event { false }, eos_event { false };

	Session(Virtio_media &dev, uint32_t id) : dev(dev), id(id) { }

	~Session()
	{
		_close_decoder();
		_free_buffers(out);
		_free_buffers(cap);
	}


	/*************
	 ** Formats **
	 *************/

	uint32_t _stride()   const { return (width + 1) & ~1u; }
	size_t _luma_size()   const { return (size_t)_stride()*height; }
	size_t _chroma_size() const { return (size_t)_stride()*((height + 1)/2); }

	unsigned _planes(Buffer_queue const &q) const {
		return &q == &cap && frame_format == NM12 ? 2 : 1; }

	size_t _plane_size(Buffer_queue const &q, unsigned plane) const
	{
		if (&q == &out)           return input_size;
		if (frame_format == NV12) return _luma_size() + _chroma_size();
		return plane ? _chroma_size() : _luma_size();
	}

	Buffer_queue *_queue(uint32_t type) {
		return type == out.type ? &out : type == cap.type ? &cap : nullptr; }

	void _describe(Buffer_queue const &q, V4l2::Format &f) const
	{
		uint32_t const type = f.type;
		f = { };
		f.type         = type;
		f.width        = width;
		f.height       = height;
		f.pixelformat  = &q == &out ? coded.fourcc : frame_format;
		f.field        = V4l2::FIELD_NONE;
		f.colorspace   = colorspace;
		f.ycbcr_enc    = ycbcr_enc;
		f.quantization = quantization;
		f.xfer_func    = xfer_func;
		f.num_planes   = (uint8_t)_planes(q);
		for (unsigned i = 0; i < f.num_planes; i++)
			f.plane[i] = { .sizeimage    = (uint32_t)_plane_size(q, i),
			               .bytesperline = &q == &out ? 0 : _stride(),
			               .reserved     = { } };
	}

	uint32_t enum_fmt(V4l2::Fmtdesc &d)
	{
		Buffer_queue const * const q = _queue(d.type);
		uint32_t const frame_formats[] { NV12, NM12 };

		if (!q || d.index >= (q == &out ? sizeof(coded_formats)/sizeof(coded_formats[0]) : 2))
			return E_INVAL;

		d = { .index       = d.index,
		      .type        = d.type,
		      .flags       = q == &out ? uint32_t(V4l2::FMT_FLAG_COMPRESSED) : 0,
		      .description = { },
		      .pixelformat = q == &out ? coded_formats[d.index].fourcc
		                               : frame_formats[d.index],
		      .mbus_code   = 0,
		      .reserved    = { } };
		return OK;
	}

	uint32_t enum_framesizes(V4l2::Frmsizeenum &s)
	{
		bool known = s.pixel_format == NV12 || s.pixel_format == NM12;
		for (Coded_format const &f : coded_formats)
			known |= s.pixel_format == f.fourcc;

		if (!known || s.index)
			return E_INVAL;

		s = { .index       = 0,
		      .pixel_format = s.pixel_format,
		      .type        = V4l2::FRMSIZE_STEPWISE,
		      .min_width   = MIN_DIMENSION, .max_width  = MAX_DIMENSION, .step_width  = 1,
		      .min_height  = MIN_DIMENSION, .max_height = MAX_DIMENSION, .step_height = 1,
		      .reserved    = { } };
		return OK;
	}

	uint32_t g_fmt(V4l2::Format &f)
	{
		Buffer_queue const * const q = _queue(f.type);
		if (!q) return E_INVAL;
		_describe(*q, f);
		return OK;
	}

	/* the closest supported format, applied if 'set' */
	uint32_t s_fmt(V4l2::Format &f, bool set)
	{
		Buffer_queue const * const q = _queue(f.type);
		if (!q)
			return E_INVAL;

		Coded_format const orig_coded        = coded;
		uint32_t     const orig_input_size   = input_size;
		uint32_t     const orig_frame_format = frame_format;

		if (q == &out) {
			for (Coded_format const &c : coded_formats)
				if (c.fourcc == f.pixelformat) coded = c;
			input_size = (uint32_t)page_round(
				min(max(f.plane[0].sizeimage, (uint32_t)MIN_INPUT_SIZE), (uint32_t)MAX_INPUT_SIZE));
		} else if (f.pixelformat == NV12 || f.pixelformat == NM12) {
			frame_format = f.pixelformat;
		}

		bool const changed = coded.fourcc != orig_coded.fourcc || input_size != orig_input_size
		                  || frame_format != orig_frame_format;
		bool const refused = set && changed && q->count;

		if (set && !refused && q == &out) {
			colorspace   = f.colorspace;
			ycbcr_enc    = f.ycbcr_enc;
			quantization = f.quantization;
			xfer_func    = f.xfer_func;
		}

		_describe(*q, f);

		if (!set || refused) {
			coded        = orig_coded;
			input_size   = orig_input_size;
			frame_format = orig_frame_format;
		}
		return refused ? E_BUSY : OK;
	}

	/* the visible part is the whole frame, setting one returns it unchanged */
	uint32_t selection(V4l2::Selection &s, bool set)
	{
		bool const known =
			s.target == V4l2::SEL_CROP || s.target == V4l2::SEL_COMPOSE || (!set && (
			s.target <= V4l2::SEL_CROP_BOUNDS ||
			(s.target >= V4l2::SEL_COMPOSE && s.target <= V4l2::SEL_COMPOSE_BOUNDS)));

		if ((s.type != V4l2::TYPE_CAPTURE && s.type != V4l2::TYPE_CAPTURE_MPLANE) || !known)
			return E_INVAL;

		s.r = { .left = 0, .top = 0, .width = width, .height = height };
		return OK;
	}

	static uint32_t control(uint32_t id, int32_t &value)
	{
		if (id != V4l2::CID_MIN_BUFFERS_FOR_CAPTURE)
			return E_INVAL;
		value = CAPTURE_BUFFERS;
		return OK;
	}


	/*************
	 ** Buffers **
	 *************/

	void _free_buffers(Buffer_queue &q)
	{
		for (unsigned i = 0; i < q.count; i++) {
			for (Memory *m : q.buffers[i].mem)
				if (m) dev._free_memory(*m);
			q.buffers[i] = { };
		}
		q.count = 0;
		q.pending.clear();
	}

	uint32_t reqbufs(V4l2::Requestbuffers &r)
	{
		Buffer_queue * const q = _queue(r.type);
		if (!q || (r.memory != V4l2::MEMORY_MMAP
		           && !(q == &cap && r.memory == V4l2::MEMORY_DMABUF)))
			return E_INVAL;

		if (q->streaming) {
			if (r.count) return E_BUSY;
			streamoff(r.type);
		}

		/* the decoder holds the bitstream buffers it knows as long as it exists */
		if (q == &out && q->count)
			_close_decoder();

		_free_buffers(*q);

		r.count        = min(r.count, uint32_t(q == &out ? MAX_INPUTS : MAX_BUFFERS));
		r.capabilities = V4l2::BUF_CAP_MMAP | V4l2::BUF_CAP_ORPHANED
		               | (q == &cap ? uint32_t(V4l2::BUF_CAP_DMABUF) : 0);
		r.flags        = 0;
		q->memory      = r.memory;

		for (; q->count < r.count; q->count++) {
			Buffer &b = q->buffers[q->count];
			b.planes = _planes(*q);
			for (unsigned i = 0; i < b.planes; i++) {
				b.size[i] = (uint32_t)page_round(_plane_size(*q, i));
				if (q->memory != V4l2::MEMORY_MMAP)
					continue;
				b.mem[i] = dev._alloc_memory(id, b.size[i]);
				if (!b.mem[i]) {
					q->count++;   /* the plane before is to be freed too */
					_free_buffers(*q);
					return E_NOMEM;
				}
			}
		}

		if (q == &cap)
			fitting = true;

		return OK;
	}

	void _describe(Buffer_queue const &q, unsigned index, V4l2::Buffer &d, V4l2::Plane *planes) const
	{
		Buffer const &b = q.buffers[index];

		d.index     = index;
		d.type      = q.type;
		d.bytesused = 0;
		d.flags     = V4l2::BUF_FLAG_TIMESTAMP_COPY | b.flags
		            | (b.queued ? uint32_t(V4l2::BUF_FLAG_QUEUED) : 0);
		d.field     = V4l2::FIELD_NONE;
		d.tv_sec    = b.tv_sec;
		d.tv_usec   = b.tv_usec;
		d.sequence  = b.sequence;
		d.memory    = q.memory;
		d.length    = b.planes;

		for (unsigned i = 0; i < b.planes; i++) {
			planes[i] = { };
			planes[i].bytesused  = b.bytesused[i];
			planes[i].length     = b.size[i];
			if (b.mem[i])
				planes[i].mem_offset = b.mem[i]->offset;
		}
	}

	/* the queue of a buffer payload, or nullptr if the payload is not valid */
	Buffer_queue *_queue_of(V4l2::Buffer const &d, size_t payload_size)
	{
		Buffer_queue * const q = _queue(d.type);

		if (!q || d.index >= q->count || d.length > V4l2::MAX_PLANES
		 || d.length < q->buffers[d.index].planes
		 || payload_size < sizeof(d) + d.length*sizeof(V4l2::Plane))
			return nullptr;

		return q;
	}

	uint32_t querybuf(V4l2::Buffer &d, size_t payload_size)
	{
		Buffer_queue const * const q = _queue_of(d, payload_size);
		if (!q) return E_INVAL;
		_describe(*q, d.index, d, (V4l2::Plane *)(&d + 1));
		return OK;
	}

	uint32_t qbuf(V4l2::Buffer &d, size_t payload_size)
	{
		V4l2::Plane  * const planes = (V4l2::Plane *)(&d + 1);
		Buffer_queue * const q      = _queue_of(d, payload_size);

		if (!q || d.memory != q->memory)
			return E_INVAL;

		Buffer &b = q->buffers[d.index];
		if (b.queued) return E_INVAL;
		if (failed)   return E_IO;

		if (q == &out) {
			size_t const size = b.mem[0]->ds.size();
			if (planes[0].bytesused > size || planes[0].data_offset)
				return E_INVAL;
			b.bytesused[0] = planes[0].bytesused ? planes[0].bytesused : (uint32_t)size;
			b.tv_sec  = d.tv_sec;
			b.tv_usec = d.tv_usec;
		}

		/* the UUIDs of the planes follow the planes */
		if (q->memory == V4l2::MEMORY_DMABUF) {
			if (payload_size < sizeof(d) + d.length*(sizeof(V4l2::Plane) + sizeof(b.uuid[0])))
				return E_INVAL;
			memcpy(b.uuid, planes + d.length, b.planes*sizeof(b.uuid[0]));
		}

		b.queued = true;
		b.flags  = 0;
		q->pending.add(d.index);

		_describe(*q, d.index, d, planes);

		if (q == &out)
			feed();
		else
			/* frames are copied by the entrypoint of the devices, not the vCPU's */
			Signal_transmitter(dev._handler).submit();

		/* if this failed, the buffer is returned with an error */
		return OK;
	}

	/* pass a buffer to the guest */
	void _dequeue(Buffer_queue &q, unsigned index, uint32_t flags)
	{
		Buffer &b = q.buffers[index];
		b.queued = false;
		b.flags  = flags;

		Event &e = *new (dev._heap) Event(id, q.type, sizeof(e.dqbuf));
		e.dqbuf.hdr = { .event = Protocol::EVT_DQBUF, .session_id = id };
		_describe(q, index, e.dqbuf.buffer, e.dqbuf.planes);
		dev._submit(e);
	}

	void _submit_event(uint32_t type, uint32_t changes)
	{
		Event &e = *new (dev._heap) Event(id, 0, sizeof(e.event));
		e.event = { };
		e.event.hdr           = { .event = Protocol::EVT_EVENT, .session_id = id };
		e.event.event.type    = type;
		e.event.event.changes = changes;
		dev._submit(e);
	}

	uint32_t subscribe(V4l2::Event_subscription const &s, bool on)
	{
		bool const all = !on && s.type == V4l2::EVENT_ALL;
		bool known = all;

		if (all || (s.type == V4l2::EVENT_SOURCE_CHANGE && !s.id)) {
			source_change_event = on;
			known = true;
		}
		if (all || s.type == V4l2::EVENT_EOS) {
			eos_event = on;
			known = true;
		}
		return known ? OK : E_INVAL;
	}


	/*************
	 ** Decoder **
	 *************/

	uint32_t _open_decoder()
	{
		if (!dev._quota_available(Vdec::RAM_QUOTA))
			return E_NOMEM;

		decoder.construct(dev._env, dev._decoder_label.string());
		if (!decoder->client.constructed()) {
			warning("virtio-media: no session of the Vdec service");
			decoder.destruct();
			return E_BUSY;
		}

		vdec().sigh(dev._handler);

		if (vdec().start(coded.codec, input_size) == Vdec::Result::OK)
			return OK;

		warning("virtio-media: the decoder refuses the codec");
		decoder.destruct();
		return E_INVAL;
	}

	void _close_decoder()
	{
		decoder.destruct();

		for (auto &f : frames) f.destruct();
		num_frames = 0;

		for (Buffer &b : out.buffers) b.vdec_id = ~0u;

		ready.clear();
		have_format = flushing = failed = draining = eos = false;
		inputs = 0;
	}

	void _fail(char const *what, int code = 0)
	{
		if (failed) return;
		failed = true;

		error("virtio-media: session ", id, ": ", what, " (", code, ")");

		auto return_buffers = [&] (Buffer_queue &q) {
			q.pending.clear();
			for (unsigned i = 0; i < q.count; i++)
				if (q.buffers[i].queued)
					_dequeue(q, i, V4l2::BUF_FLAG_ERROR);
		};
		return_buffers(out);
		return_buffers(cap);
	}

	void _queue_frame(Frame &f)
	{
		if (vdec().queue_frame(f.luma_id, f.chroma_id) != Vdec::Result::OK)
			_fail("the decoder refuses a frame");
	}

	void _handle_format(Vdec::Event const &e)
	{
		format      = e;
		have_format = true;
		width       = e.width;
		height      = e.height;

		size_t   const luma = page_round(e.size0), chroma = page_round(e.size1);
		unsigned const count = min(min(e.min_frames + SPARE_FRAMES, e.max_frames),
		                           (unsigned)MAX_FRAMES);

		if (!dev._quota_available(count*(luma + chroma))) {
			_fail("no RAM or caps for the frames");
			return;
		}

		for (; num_frames < count; num_frames++) {
			frames[num_frames].construct(dev._env, luma, chroma);
			Frame &f = *frames[num_frames];

			auto add = [&] (Attached_ram_dataspace &ds, Vdec::Buffer_id &id) {
				Vdec::Add_result const r = vdec().add_buffer(ds.cap(), 0, ds.size());
				id = r.id;
				return r.result == Vdec::Result::OK;
			};

			if (!add(f.luma, f.luma_id) || !add(f.chroma, f.chroma_id)) {
				_fail("the decoder refuses a frame buffer");
				return;
			}
		}

		for (unsigned i = 0; i < num_frames && !failed; i++)
			_queue_frame(*frames[i]);

		/* buffers for another size wait for the guest to replace them */
		fitting = true;
		for (unsigned i = 0; i < cap.count; i++)
			for (unsigned p = 0; p < cap.buffers[i].planes; p++)
				if (cap.buffers[i].size[p] < _plane_size(cap, p))
					fitting = false;

		if (source_change_event)
			_submit_event(V4l2::EVENT_SOURCE_CHANGE, V4l2::SRC_CH_RESOLUTION);
	}

	Frame *_frame(Vdec::Buffer_id luma_id, unsigned &index)
	{
		for (index = 0; index < num_frames; index++)
			if (frames[index]->luma_id == luma_id)
				return &*frames[index];
		return nullptr;
	}

	void _input_done(Vdec::Buffer_id vdec_id, uint32_t flags)
	{
		/* buffers of before a flush are the guest's already */
		if (flushing) return;

		for (unsigned i = 0; i < out.count; i++)
			if (out.buffers[i].vdec_id == vdec_id && out.buffers[i].queued)
				_dequeue(out, i, flags);
	}

	void _handle_event(Vdec::Event const &e)
	{
		unsigned index = 0;

		switch (e.type) {

		case Vdec::Event::INPUT_DONE:
			_input_done(e.id0, 0);
			break;

		case Vdec::Event::FORMAT:
			_handle_format(e);
			break;

		case Vdec::Event::FRAME:
			if (flushing) break;
			if (Frame * const f = _frame(e.id0, index)) {
				f->tv_sec  = e.timestamp_us / 1000000;
				f->tv_usec = e.timestamp_us % 1000000;
				ready.add(index);
			}
			break;

		case Vdec::Event::EOS:
			if (!flushing) eos = true;
			break;

		case Vdec::Event::FLUSHED:
			flushing = false;
			inputs   = 0;
			for (unsigned i = 0; i < num_frames && !failed; i++)
				_queue_frame(*frames[i]);
			break;

		case Vdec::Event::ERROR:
			if (e.id0 == Vdec::NO_BUFFER) {
				_fail("the decoder reports an error", e.code);
				break;
			}
			if (flushing) break;
			if (Frame * const f = _frame(e.id0, index)) {
				if (e.code != -int(E_IO)) {
					_fail("the decoder cannot use a frame", e.code);
					break;
				}
				/* damaged picture */
				warning("virtio-media: frame dropped");
				_queue_frame(*f);
			} else {
				_input_done(e.id0, V4l2::BUF_FLAG_ERROR);
			}
			break;

		case Vdec::Event::NONE:
			break;
		}
	}

	/* give the guest's bitstream to the decoder as far as it takes it */
	void feed()
	{
		if (!decoder.constructed() || failed || flushing || !out.streaming)
			return;

		while (out.pending.count && (!stopped || before_stop)) {

			Buffer &b = out.buffers[out.pending.head()];
			Attached_ram_dataspace &ds = b.mem[0]->ds;

			if (b.vdec_id == ~0u) {
				Vdec::Add_result const r = vdec().add_buffer(ds.cap(), 0, ds.size());
				if (r.result != Vdec::Result::OK) {
					_fail("the decoder refuses a bitstream buffer");
					return;
				}
				b.vdec_id = r.id;
			}

			/* the guest writes through its cache, the decoder reads the memory */
			cache_clean_invalidate_data((addr_t)ds.local_addr<void>(), b.bytesused[0]);

			Vdec::Result const result =
				vdec().queue_input(b.vdec_id, b.bytesused[0],
				                  (uint64_t)b.tv_sec*1000000 + b.tv_usec);

			/* goes on with INPUT_DONE */
			if (result == Vdec::Result::NO_BUFFERS)
				return;

			if (result != Vdec::Result::OK) {
				_fail("the decoder refuses the bitstream");
				return;
			}

			out.pending.drop();
			inputs++;
			if (stopped) before_stop--;
		}

		if (stopped && !draining) {
			if (!inputs)
				draining = eos = true;
			else if (have_format && vdec().drain() == Vdec::Result::OK)
				draining = true;
		}
	}

	/* call 'fn' with the writer of a plane, false if its memory is gone */
	bool _with_plane(Buffer &b, unsigned plane, auto const &fn)
	{
		if (b.mem[plane]) {
			Shared_buffers::Range const range { b.mem[plane]->ds.local_addr<char>(),
			                                    b.mem[plane]->ds.size() };
			Plane_writer writer { &range, 1 };
			return fn(writer);
		}

		bool ok = false;
		dev._shared_buffers.with_ranges(b.uuid[plane], [&] (Shared_buffers::Range const *ranges,
		                                                      unsigned count) {
			Plane_writer writer { ranges, count };
			ok = fn(writer); });
		return ok;
	}

	bool _copy(Frame &f, Buffer &b)
	{
		f.invalidate();

		size_t const stride = _stride();

		auto write_luma = [&] (Plane_writer &w) {
			return w.write_rows(f.luma.local_addr<char>(), format.stride0, width, stride, height); };

		auto write_chroma = [&] (Plane_writer &w) {
			return w.write_rows(f.chroma.local_addr<char>(), format.stride1, stride, stride,
			                    (height + 1)/2); };

		b.bytesused[0] = (uint32_t)(_luma_size() + (b.planes == 2 ? 0 : _chroma_size()));
		b.bytesused[1] = b.planes == 2 ? (uint32_t)_chroma_size() : 0;
		b.tv_sec  = f.tv_sec;
		b.tv_usec = f.tv_usec;

		if (b.planes == 2)
			return _with_plane(b, 0, write_luma) && _with_plane(b, 1, write_chroma);

		return _with_plane(b, 0, [&] (Plane_writer &w) {
			return write_luma(w) && write_chroma(w); });
	}

	/* pass decoded frames to the guest, after the last one its end mark */
	void _output()
	{
		while (cap.streaming && fitting && !failed && cap.pending.count && (ready.count || eos)) {

			unsigned const index = cap.pending.head();
			Buffer &b = cap.buffers[index];
			cap.pending.drop();
			b.sequence = sequence++;

			if (ready.count) {
				Frame &f = *frames[ready.head()];
				ready.drop();
				_dequeue(cap, index, _copy(f, b) ? 0 : uint32_t(V4l2::BUF_FLAG_ERROR));

				/* the decoder needs no frames after its last one */
				if (!eos && !flushing) _queue_frame(f);
				continue;
			}

			eos = false;
			b.bytesused[0] = b.bytesused[1] = 0;
			b.tv_sec = b.tv_usec = 0;
			_dequeue(cap, index, V4l2::BUF_FLAG_LAST);
			if (eos_event)
				_submit_event(V4l2::EVENT_EOS, 0);
		}
	}

	void handle()
	{
		while (decoder.constructed() && !failed) {
			Vdec::Event const e = vdec().pop_event();
			if (e.type == Vdec::Event::NONE)
				break;
			_handle_event(e);
		}
		feed();
		_output();
	}

	/* drop what the decoder has, it goes on with the next input */
	void _flush()
	{
		ready.clear();
		stopped = draining = eos = false;
		before_stop = 0;

		if (!decoder.constructed() || (!failed && (flushing || !inputs)))
			return;

		/* without a format, the decoder still waits for the header */
		if (!failed && have_format && vdec().flush() == Vdec::Result::OK)
			flushing = true;
		else
			_close_decoder();
	}

	uint32_t streamon(uint32_t type)
	{
		Buffer_queue * const q = _queue(type);
		if (!q || !q->count)
			return E_INVAL;

		if (q == &out && !decoder.constructed())
			if (uint32_t const e = _open_decoder())
				return e;

		q->streaming = true;
		if (q == &out)
			feed();
		Signal_transmitter(dev._handler).submit();
		return OK;
	}

	uint32_t streamoff(uint32_t type)
	{
		Buffer_queue * const q = _queue(type);
		if (!q)
			return E_INVAL;

		q->streaming = false;
		q->pending.clear();
		for (unsigned i = 0; i < q->count; i++) {
			q->buffers[i].queued = false;
			q->buffers[i].flags  = 0;
		}
		dev._drop_events(id, q->type);

		/* frames stay for new CAPTURE buffers, as after a change of the format */
		if (q == &out)
			_flush();
		return OK;
	}

	uint32_t decoder_cmd(V4l2::Decoder_cmd &c, bool run)
	{
		if (c.cmd != V4l2::DEC_CMD_START && c.cmd != V4l2::DEC_CMD_STOP)
			return E_INVAL;

		c = { .cmd = c.cmd, .flags = 0, .data = { } };

		if (!run || !out.streaming)
			return OK;

		if (c.cmd == V4l2::DEC_CMD_STOP && !stopped) {
			stopped     = true;
			before_stop = out.pending.count;
			feed();
			Signal_transmitter(dev._handler).submit();
		}

		if (c.cmd == V4l2::DEC_CMD_START && stopped) {

			/* the bitstream the decoder has not finished is dropped */
			for (unsigned i = 0; i < out.count; i++)
				if (out.buffers[i].queued && !out.pending.contains(i))
					_dequeue(out, i, 0);

			_flush();
			if (!decoder.constructed())
				if (uint32_t const e = _open_decoder())
					return e;
			feed();
		}
		return OK;
	}


	/************
	 ** Ioctls **
	 ************/

	uint32_t ioctl(uint32_t code, char *payload, size_t size)
	{
		auto with = [&] <typename T> (auto const &fn) -> uint32_t {
			return size < sizeof(T) ? uint32_t(E_INVAL) : fn(*(T *)payload); };

		switch (code) {
		case V4l2::ENUM_FMT:
			return with.operator()<V4l2::Fmtdesc>([&] (auto &p) { return enum_fmt(p); });
		case V4l2::ENUM_FRAMESIZES:
			return with.operator()<V4l2::Frmsizeenum>([&] (auto &p) { return enum_framesizes(p); });
		case V4l2::G_FMT:
			return with.operator()<V4l2::Format>([&] (auto &p) { return g_fmt(p); });
		case V4l2::S_FMT:
		case V4l2::TRY_FMT:
			return with.operator()<V4l2::Format>([&] (auto &p) {
				return s_fmt(p, code == V4l2::S_FMT); });
		case V4l2::REQBUFS:
			return with.operator()<V4l2::Requestbuffers>([&] (auto &p) { return reqbufs(p); });
		case V4l2::QUERYBUF:
			return with.operator()<V4l2::Buffer>([&] (auto &p) { return querybuf(p, size); });
		case V4l2::QBUF:
			return with.operator()<V4l2::Buffer>([&] (auto &p) { return qbuf(p, size); });
		case V4l2::STREAMON:
			return with.operator()<uint32_t>([&] (auto &p) { return streamon(p); });
		case V4l2::STREAMOFF:
			return with.operator()<uint32_t>([&] (auto &p) { return streamoff(p); });
		case V4l2::G_CTRL:
			return with.operator()<V4l2::Control>([&] (auto &p) { return control(p.id, p.value); });
		case V4l2::G_EXT_CTRLS:
			return with.operator()<V4l2::Ext_controls>([&] (auto &p) -> uint32_t {
				V4l2::Ext_control * const c = (V4l2::Ext_control *)(&p + 1);
				if (p.count > (size - sizeof(p))/sizeof(*c))
					return E_INVAL;
				for (p.error_idx = 0; p.error_idx < p.count; p.error_idx++)
					if (uint32_t const e = control(c[p.error_idx].id, c[p.error_idx].value))
						return e;
				return OK; });
		case V4l2::SUBSCRIBE_EVENT:
		case V4l2::UNSUBSCRIBE_EVENT:
			return with.operator()<V4l2::Event_subscription>([&] (auto &p) {
				return subscribe(p, code == V4l2::SUBSCRIBE_EVENT); });
		case V4l2::G_SELECTION:
		case V4l2::S_SELECTION:
			return with.operator()<V4l2::Selection>([&] (auto &p) {
				return selection(p, code == V4l2::S_SELECTION); });
		case V4l2::DECODER_CMD:
		case V4l2::TRY_DECODER_CMD:
			return with.operator()<V4l2::Decoder_cmd>([&] (auto &p) {
				return decoder_cmd(p, code == V4l2::DECODER_CMD); });
		}
		return E_NOTTY;
	}
};


/************
 ** Memory **
 ************/

bool Virtio_media::_quota_available(size_t size) const
{
	Pd_session::Stats const stats = _env.pd().stats();

	return stats.ram.avail().value  >= size + RAM_RESERVE
	    && stats.caps.avail().value >= CAPS_RESERVE;
}


Virtio_media::Memory *Virtio_media::_alloc_memory(uint32_t session_id, size_t size)
{
	/* an allocation beyond the quotas would block the VMM */
	if (!_quota_available(size))
		return nullptr;

	return _shm.alloc_aligned(size, { .log2 = PAGE_SIZE_LOG2 }).convert<Memory *>(
		[&] (Range_allocator::Allocation &a) {
			Memory &m = *new (_heap)
				Memory(_env, size, session_id, (uint32_t)((addr_t)a.ptr - SHM_START));
			_memory.insert(&m);
			a.deallocate = false;
			return &m; },
		[&] (Alloc_error) { return (Memory *)nullptr; });
}


void Virtio_media::_destroy_memory(Memory &m)
{
	_memory.remove(&m);
	_shm.free((void *)(addr_t(SHM_START) + m.offset));
	destroy(_heap, &m);
}


void Virtio_media::_free_memory(Memory &m)
{
	if (m.maps)
		m.freed = true;
	else
		_destroy_memory(m);
}


uint32_t Virtio_media::_map(uint32_t session_id, uint32_t offset, Protocol::Mmap_resp &resp)
{
	for (Memory *m = _memory.first(); m; m = m->next()) {
		if (m->session_id != session_id || m->offset != offset || m->freed)
			continue;

		if (!m->maps) {
			bool const ok = _vm.attach(m->ds.cap(), SHM_START + m->offset,
			                           { .offset = 0, .size = m->ds.size(),
			                             .executable = false, .writeable = true }).ok();
			if (!ok)
				return E_NOMEM;
		}
		m->maps++;
		resp.driver_addr = m->offset;
		resp.len         = m->ds.size();
		return OK;
	}
	return E_INVAL;
}


uint32_t Virtio_media::_unmap(uint64_t driver_addr)
{
	for (Memory *m = _memory.first(); m; m = m->next()) {
		if (m->offset != driver_addr || !m->maps)
			continue;

		if (!--m->maps) {
			_vm.detach(SHM_START + m->offset, m->ds.size());
			if (m->freed)
				_destroy_memory(*m);
		}
		return OK;
	}
	return E_INVAL;
}


/**************
 ** Sessions **
 **************/

Virtio_media::Session *Virtio_media::_session(uint32_t id) {
	return id < MAX_SESSIONS ? _sessions[id] : nullptr; }


uint32_t Virtio_media::_open(uint32_t &id)
{
	if (!_quota_available(sizeof(Session)))
		return E_NOMEM;

	for (id = 0; id < MAX_SESSIONS; id++)
		if (!_sessions[id]) {
			_sessions[id] = new (_heap) Session(*this, id);
			return OK;
		}
	return E_BUSY;
}


void Virtio_media::_close(uint32_t id)
{
	Session * const s = _session(id);
	if (!s) return;

	destroy(_heap, s);
	_sessions[id] = nullptr;

	_drop_events(id, 0);
	_drop_events(id, V4l2::TYPE_OUTPUT_MPLANE);
	_drop_events(id, V4l2::TYPE_CAPTURE_MPLANE);
}


/************
 ** Events **
 ************/

void Virtio_media::_submit(Event &e)
{
	/* the guest does not take its events */
	if (_num_events == MAX_EVENTS) {
		warning("virtio-media: event dropped");
		destroy(_heap, &e);
		return;
	}

	_events.enqueue(e);
	_num_events++;
	_send_events();
}


void Virtio_media::_send_events()
{
	bool sent = false;

	while (_event_count && !_events.empty())
		_events.dequeue([&] (Event &e) {
			Index const head = _event_chains[_event_head];
			_event_head = (_event_head + 1) % Virtio_split_queue::MAX_SIZE;
			_event_count--;
			_num_events--;

			/* not only called for an access of the guest, which catches this */
			size_t off = 0;
			try {
				_queue[EVENT]->for_each_buffer(head, [&] (Byte_range_ptr const &b, bool write) {
					if (!write || off >= e.size) return;
					size_t const n = min(b.num_bytes, e.size - off);
					memcpy(b.start, (char const *)&e.dqbuf + off, n);
					off += n;
				});
			} catch (Vmm::Exception &) {
				warning("virtio-media: invalid event buffer"); }

			_queue[EVENT]->complete(head, off);
			sent = true;
			destroy(_heap, &e);
		});

	if (sent && _queue[EVENT]->inject_irq())
		_buffer_notification();
}


void Virtio_media::_drop_events(uint32_t session_id, uint32_t buf_type)
{
	Fifo<Event> kept { };

	_events.dequeue_all([&] (Event &e) {
		if (e.session_id == session_id && e.buf_type == buf_type) {
			destroy(_heap, &e);
			_num_events--;
		} else
			kept.enqueue(e);
	});
	kept.dequeue_all([&] (Event &e) { _events.enqueue(e); });
}


/**************
 ** Commands **
 **************/

void Virtio_media::_command(Index head)
{
	size_t in = 0;
	_queue[COMMAND]->for_each_buffer(head, [&] (Byte_range_ptr const &b, bool write) {
		if (write) return;
		size_t const n = min(b.num_bytes, sizeof(_request) - in);
		memcpy(_request + in, b.start, n);
		in += n;
	});

	/* fields the guest did not send read as zero */
	if (in < sizeof(Protocol::Command))
		bzero(_request + in, sizeof(Protocol::Command) - in);

	Protocol::Command const c = *(Protocol::Command const *)_request;

	Protocol::Response &hdr = *(Protocol::Response *)_response;
	hdr = { .status = E_INVAL, .reserved = 0 };
	size_t out = sizeof(hdr);

	switch (c.cmd) {

	case Protocol::CMD_OPEN: {
		Protocol::Open_resp resp { };
		resp.hdr.status = _open(resp.session_id);
		memcpy(_response, &resp, out = sizeof(resp));
		break;
	}

	case Protocol::CMD_CLOSE:
		_close(c.session_id);
		hdr.status = OK;
		break;

	case Protocol::CMD_IOCTL:
		if (Session * const s = _session(c.session_id)) {
			if (in < Protocol::CMD_IOCTL_SIZE)
				break;
			char * const payload = _request + Protocol::CMD_IOCTL_SIZE;
			size_t const size    = in - Protocol::CMD_IOCTL_SIZE;

			hdr.status = s->ioctl(c.code, payload, size);

			/* the index of the refused control is returned with the error */
			if (!hdr.status || c.code == V4l2::G_EXT_CTRLS) {
				size_t const n = min(size, sizeof(_response) - sizeof(hdr));
				memcpy(_response + sizeof(hdr), payload, n);
				out += n;
			}
		}
		break;

	case Protocol::CMD_MMAP: {
		Protocol::Mmap_resp resp { };
		resp.hdr.status = _map(c.session_id, c.offset, resp);
		memcpy(_response, &resp, out = sizeof(resp));
		break;
	}

	case Protocol::CMD_MUNMAP:
		hdr.status = _unmap(c.driver_addr);
		break;
	}

	size_t written = 0;
	_queue[COMMAND]->for_each_buffer(head, [&] (Byte_range_ptr const &b, bool write) {
		if (!write || written >= out) return;
		size_t const n = min(b.num_bytes, out - written);
		memcpy(b.start, _response + written, n);
		written += n;
	});
	_queue[COMMAND]->complete(head, written);
}


void Virtio_media::_notify(unsigned queue)
{
	if (queue == EVENT) {
		_queue[EVENT]->for_each_new([&] (Index head) {
			if (_event_count == Virtio_split_queue::MAX_SIZE) return;
			_event_chains[(_event_head + _event_count++) % Virtio_split_queue::MAX_SIZE] = head;
		});
		_send_events();
		return;
	}

	_queue[COMMAND]->for_each_new([&] (Index head) { _command(head); });
	if (_queue[COMMAND]->inject_irq())
		_buffer_notification();
}


void Virtio_media::_handle()
{
	Genode::Mutex::Guard guard(_mutex);

	for (Session *s : _sessions)
		if (s) s->handle();
}


Virtio_media::Virtio_media(const char * const  name,
                           const uint64_t      addr,
                           const uint64_t      size,
                           unsigned            irq,
                           Cpu                &cpu,
                           Space              &bus,
                           Ram                &ram,
                           Virtio_device_list &list,
                           Env                &env,
                           Heap               &heap,
                           Vm_connection      &vm,
                           Shared_buffers     &shared_buffers)
:
	Virtio_device<Virtio_chain_queue, 2>(name, addr, size, irq, cpu, bus, ram, list, DEVICE_ID),
	_env(env), _heap(heap), _vm(vm), _shared_buffers(shared_buffers), _decoder_label(name),
	_handler(cpu, env.ep(), *this, &Virtio_media::_handle)
{
	if (_shm.add_range(SHM_START, SHM_SIZE).failed())
		error("virtio-media: no range for the shared memory");

	/* the only region, so the guest's SHMSel does not matter */
	_shm_len_low  .set(SHM_SIZE);
	_shm_len_high .set(0);
	_shm_base_low .set(SHM_START);
	_shm_base_high.set(0);
}
