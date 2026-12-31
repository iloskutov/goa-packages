/*
 * \brief  Video decoder as virtio-media device
 * \author Ivan Loskutov
 * \date   2026-12-28
 *
 * The guest sees a V4L2 stateful decoder (multi-planar memory-to-memory
 * device). Each V4L2 session that decodes has a session of the Vdec service.
 *
 * Bitstream (the V4L2 OUTPUT queue): the guest's buffers are memory of the
 * VMM, which the guest maps from the device's shared-memory region and the
 * decoder reads in place.
 *
 * Frames (CAPTURE): the decoder writes into frames of the VMM, which are
 * copied into the guest's buffers: memory of the VMM as for the bitstream, or
 * resources of the GPU device (V4L2_MEMORY_DMABUF), of which the guest pages
 * are written ('Shared_buffers'). So the number and the layout of the
 * guest's buffers are independent of the decoder, and no frame is lost while
 * the guest replaces its buffers for a new format.
 *
 * The size of the frames is the one of the stream's first header, a change
 * within the stream is not supported.
 */

/*
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _VIRTIO_MEDIA_H_
#define _VIRTIO_MEDIA_H_

#include <base/allocator_avl.h>
#include <base/attached_ram_dataspace.h>
#include <base/connection.h>
#include <util/fifo.h>
#include <vdec_session/vdec_session.h>
#include <vm_session/connection.h>

#include <board.h>
#include <v4l2.h>
#include <shared_buffers.h>
#include <virtio_chain_queue.h>

namespace Vmm { class Virtio_media; }


class Vmm::Virtio_media : public Virtio_device<Virtio_chain_queue, 2>
{
	private:

		using Vdec  = Vdec_session::Session;
		using Index = Virtio_chain_queue::Index;

		Virtio_media(Virtio_media const &) = delete;
		Virtio_media &operator = (Virtio_media const &) = delete;

		enum Queue_id { COMMAND, EVENT };

		enum Errno : uint32_t {
			OK = 0, E_IO = 5, E_NOMEM = 12, E_BUSY = 16, E_INVAL = 22, E_NOTTY = 25 };

		enum {
			DEVICE_ID       = 48,
			PAGE_SIZE_LOG2  = 12,
			MAX_SESSIONS    = 128,         /* opened, not decoding */
			MAX_BUFFERS     = 32,          /* of a V4L2 queue */
			MAX_INPUTS      = 16,          /* of them for the bitstream */
			MAX_FRAMES      = (Vdec::MAX_BUFFERS - MAX_INPUTS)/2,  /* of the decoder */
			MAX_EVENTS      = 1024,        /* that wait for the guest */
			SPARE_FRAMES    = 2,           /* decoded ones that wait for the guest */
			MIN_INPUT_SIZE  = 1024*1024,
			MAX_INPUT_SIZE  = 4*1024*1024,
			MIN_DIMENSION   = 32,
			MAX_DIMENSION   = 4096,
			CAPTURE_BUFFERS = 4,           /* V4L2_CID_MIN_BUFFERS_FOR_CAPTURE */
			MAX_PAYLOAD     = 2048,        /* of an ioctl, without the command */
			RAM_RESERVE     = 1024*1024,   /* kept free of buffers */
			CAPS_RESERVE    = 100,
		};

		/*
		 * Memory of a plane, mapped by the guest from the shared-memory region.
		 * It outlives its buffer while the guest maps it.
		 */
		struct Memory : List<Memory>::Element
		{
			Attached_ram_dataspace ds;
			uint32_t const session_id;
			uint32_t const offset;      /* in the shared-memory region */
			unsigned       maps  { 0 };
			bool           freed { false };

			Memory(Env &env, size_t size, uint32_t session_id, uint32_t offset)
			: ds(env.ram(), env.rm(), size), session_id(session_id), offset(offset) { }
		};

		struct Buffer
		{
			Memory  *mem[2]  { };             /* V4L2_MEMORY_MMAP */
			uint32_t size[2] { };
			unsigned planes  { 0 };

			Shared_buffers::Uuid uuid[2] { };  /* V4L2_MEMORY_DMABUF */

			bool     queued { false };
			int64_t  tv_sec { 0 }, tv_usec { 0 };
			uint32_t bytesused[2] { };
			uint32_t flags { 0 }, sequence { 0 };

			Vdec::Buffer_id vdec_id { ~0u };
		};

		/* FIFO of buffer indices */
		struct Indices
		{
			unsigned _values[MAX_BUFFERS] { };
			unsigned _head = 0, count = 0;

			void add(unsigned v) { _values[(_head + count++) % MAX_BUFFERS] = v; }

			unsigned head() const { return _values[_head]; }

			void drop() { _head = (_head + 1) % MAX_BUFFERS; count--; }

			bool contains(unsigned v) const
			{
				for (unsigned i = 0; i < count; i++)
					if (_values[(_head + i) % MAX_BUFFERS] == v) return true;
				return false;
			}

			void clear() { count = 0; }
		};

		struct Buffer_queue
		{
			V4l2::Buf_type const type;

			Buffer   buffers[MAX_BUFFERS] { };
			unsigned count     { 0 };
			uint32_t memory    { V4l2::MEMORY_MMAP };
			bool     streaming { false };
			Indices  pending { };        /* queued, not handled yet */
		};

		/* frame of the decoder: cached, as reading uncached memory is slow */
		struct Frame
		{
			Attached_ram_dataspace luma, chroma;

			Vdec::Buffer_id luma_id { ~0u }, chroma_id { ~0u };

			int64_t tv_sec { 0 }, tv_usec { 0 };

			Frame(Env &, size_t luma_size, size_t chroma_size);

			void invalidate();
		};

		struct Event : Fifo<Event>::Element
		{
			uint32_t const session_id, buf_type;
			size_t   const size;
			union {
				Virtio_media_protocol::Dqbuf_event dqbuf;
				Virtio_media_protocol::V4l2_event  event;
			};

			Event(uint32_t session_id, uint32_t buf_type, size_t size)
			: session_id(session_id), buf_type(buf_type), size(size), dqbuf() { }
		};

		struct Decoder;
		struct Session;

		Env           &_env;
		Heap          &_heap;
		Vm_connection &_vm;

		Shared_buffers &_shared_buffers;

		Session_label const _decoder_label;

		Allocator_avl _shm { &_heap };   /* shared-memory region, guest-physical */
		List<Memory>  _memory { };

		Session *_sessions[MAX_SESSIONS] { };

		/* chains of the event queue that wait for an event, and the reverse */
		Index    _event_chains[Virtio_split_queue::MAX_SIZE] { };
		unsigned _event_head = 0, _event_count = 0;

		Fifo<Event> _events { };
		unsigned    _num_events = 0;

		/* requests are handled one at a time, under the mutex */
		char _request[sizeof(Virtio_media_protocol::Command) + MAX_PAYLOAD] { };
		char _response[sizeof(Virtio_media_protocol::Response) + MAX_PAYLOAD] { };

		Cpu::Signal_handler<Virtio_media> _handler;

		struct Config_area : Mmio_register
		{
			struct { uint32_t caps, type; char card[32]; } _config {
				.caps = V4l2::CAP_VIDEO_M2M_MPLANE | V4l2::CAP_EXT_PIX_FORMAT
				      | V4l2::CAP_STREAMING,
				.type = 0,  /* /dev/video<n> */
				.card = "Genode video decoder" };

			Register read(Address_range &range, Cpu &) override
			{
				Register value = 0;
				if (range.start() + range.size() <= sizeof(_config)
				 && range.size() <= sizeof(value))
					memcpy(&value, (char *)&_config + range.start(), range.size());
				return value;
			}

			void write(Address_range &, Cpu &, Register) override { }

			Config_area(Virtio_media &dev)
			: Mmio_register("MediaConfigArea", Mmio_register::RW, 0x100,
			                sizeof(_config), dev.registers()) { }
		} _config_area { *this };

		bool _quota_available(size_t) const;

		Memory *_alloc_memory(uint32_t session_id, size_t size);
		void    _free_memory(Memory &);
		void    _destroy_memory(Memory &);

		uint32_t _map(uint32_t session_id, uint32_t offset,
		              Virtio_media_protocol::Mmap_resp &);
		uint32_t _unmap(uint64_t driver_addr);

		Session *_session(uint32_t id);
		uint32_t _open(uint32_t &id);
		void     _close(uint32_t id);

		void _submit(Event &);
		void _send_events();
		void _drop_events(uint32_t session_id, uint32_t buf_type);

		void _command(Index);
		void _notify(unsigned) override;
		void _handle();

	public:

		Virtio_media(const char * const  name,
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
		             Shared_buffers     &shared_buffers);
};

#endif /* _VIRTIO_MEDIA_H_ */
