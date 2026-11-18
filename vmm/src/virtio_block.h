/*
 * \brief  Virtio Block implementation
 * \author Stefan Kalkowski
 * \date   2020-12-22
 */

/*
 * Copyright (C) 2020 Genode Labs GmbH
 *
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _VIRTIO_BLOCK_H_
#define _VIRTIO_BLOCK_H_

#include <base/log.h>
#include <block_session/connection.h>

#include <virtio_device.h>

namespace Vmm
{
	class Virtio_block_queue;
	class Virtio_block_request;
	class Virtio_block_device;

	using namespace Genode;
}


class Vmm::Virtio_block_queue : public Virtio_split_queue
{
	private:

		Ring_index _used_idx {};

		friend class Virtio_block_request;
		friend class Virtio_block_device;

	public:

		using Virtio_split_queue::Virtio_split_queue;

		template <typename FUNC>
		bool notify(FUNC func)
		{
			memory_barrier();
			for (Ring_index avail_idx = _avail.current();
			     _cur_idx != avail_idx; _cur_idx.inc()) {
				func(_avail.get(_cur_idx), _descriptors, _ram);
			}
			return false;
		}

		void ack(Descriptor_index id, size_t written)
		{
			_used.add(_used_idx, id, written);
			_used_idx.inc();
			_used.write<Used_queue::Idx>(_used_idx.idx());
			memory_barrier();
		}
};


class Vmm::Virtio_block_request
{
	public:

		struct Invalid_request : Genode::Exception {};

		/* data descriptors per request, announced as 'seg_max' */
		enum { SEG_MAX = 126 };

	private:

		using Index            = Virtio_block_queue::Descriptor_index;
		using Descriptor       = Virtio_block_queue::Descriptor;
		using Descriptor_array = Virtio_block_queue::Descriptor_array;

		struct Request
		{
			enum Type {
				READ         = 0,
				WRITE        = 1,
				FLUSH        = 4,
				DISCARD      = 11,
				WRITE_ZEROES = 13,
			};

			uint32_t type;
			uint32_t reserved;
			uint64_t sector;
		};

		enum Status { OK, IO_ERROR, UNSUPPORTED };

		Index _next(Descriptor &desc) {
			if (!Descriptor::Flags::Next::get(desc.flags())) {
				throw Invalid_request(); }
			return desc.next();
		}

		Descriptor_array &_array;
		Ram              &_ram;

		template <typename T>
		T * _desc_addr(Descriptor const &desc) const {
			return (T*) _ram.to_local_range({(char *)desc.address(), desc.length()}).start; }

		struct Segment { char *start; size_t size; };

		Index              _request_idx;
		Descriptor         _request    { _array.get(_request_idx)       };
		Request           &_vbr        { *_desc_addr<Request>(_request) };
		Segment            _segments[SEG_MAX] { };
		unsigned           _count      { 0 };
		size_t             _size       { 0 };
		Index              _status_idx { _data_chain(_next(_request)) };
		Descriptor         _status     { _array.get(_status_idx) };
		size_t             _written    { 0 };

		/*
		 * Collect the data descriptors of the chain from 'idx' on, return
		 * the index of the last descriptor, which takes the status
		 */
		Index _data_chain(Index idx)
		{
			for (;;) {
				Descriptor desc = _array.get(idx);
				if (!Descriptor::Flags::Next::get(desc.flags()))
					break;
				if (_count == SEG_MAX)
					throw Invalid_request();
				_segments[_count++] = { _desc_addr<char>(desc), desc.length() };
				_size += desc.length();
				idx = desc.next();
			}
			if (!_count)
				throw Invalid_request();
			return idx;
		}

		bool _write() const { return _vbr.type == Request::WRITE; }

	public:

		Virtio_block_request(Index             id,
		                     Descriptor_array &array,
		                     Ram              &ram)
		: _array(array), _ram(ram), _request_idx(id)
		{
			if (_request.length() != sizeof(Request) ||
			    _status.length()  != sizeof(uint8_t)) {
				throw Invalid_request(); }
		}

		Block::Operation const operation(Block::Session::Info &info) const
		{
			if (_vbr.type != Request::READ && _vbr.type != Request::WRITE) {
				throw Invalid_request(); }

			Block::Operation const op {
				.type = _write() ? Block::Operation::Type::WRITE
				                 : Block::Operation::Type::READ,
				.block_number = (_vbr.sector * 512) / info.block_size,
				.count        = (_size<info.block_size) ? 1 : (_size/info.block_size)
			};
			return op;
		}

		size_t size() const { return _size; }

		/**
		 * Call 'fn(char *, size_t)' for the parts of the segments that
		 * hold the bytes 'offset' to 'offset + length' of the request
		 */
		void with_segments(size_t offset, size_t length, auto const &fn) const
		{
			for (unsigned i = 0; i < _count && length; i++) {
				Segment const &seg = _segments[i];
				if (offset >= seg.size) { offset -= seg.size; continue; }
				size_t const n = min(seg.size - offset, length);
				fn(seg.start + offset, n);
				offset  = 0;
				length -= n;
			}
		}

		void done(Virtio_block_queue &queue, bool success)
		{
			*_desc_addr<uint8_t>(_status) = success ? OK : IO_ERROR;

			/* bytes written to the guest: the data of a read, the status */
			_written = (_write() ? 0 : _size) + 1;
			queue.ack(_request_idx, _written);
		}
};


class Vmm::Virtio_block_device
: public Virtio_device<Virtio_block_queue, 1>
{
	private:

		using Index            = Virtio_block_queue::Descriptor_index;
		using Descriptor_array = Virtio_block_queue::Descriptor_array;

		enum Queue_idx { REQUEST };

		enum { BLOCK_BUFFER_SIZE = 8*1024*1024 };

		struct Job : Virtio_block_request,
		             Block::Connection<Job>::Job
		{
			Job(Block::Connection<Job>                &con,
			    Block::Session::Info                  &info,
			    Virtio_block_device::Index             id,
			    Virtio_block_device::Descriptor_array &array,
			    Ram                                   &ram)
			: Virtio_block_request(id, array, ram),
			  Block::Connection<Job>::Job(con, Virtio_block_request::operation(info)) {}
		};

		Heap                                    &_heap;
		Allocator_avl                            _block_alloc { &_heap };
		Block::Connection<Job>                   _block;
		Block::Session::Info                     _block_info { _block.info() };
		Cpu::Signal_handler<Virtio_block_device> _handler;

		void _block_signal()
		{
			 Genode::Mutex::Guard guard(_mutex);
			_block.update_jobs(*this);
		}

		String<21> const _serial; /* GET_ID: the device's name */

		/*
		 * A request that is no READ or WRITE of one data buffer: GET_ID is
		 * answered with the serial, any other is completed as UNSUPPORTED
		 * (upstream left it pending, so that the guest waited forever,
		 * e.g. udev for the serial)
		 */
		void _complete_other(Index id, Descriptor_array &array, Ram &ram)
		{
			using Descriptor = Virtio_block_queue::Descriptor;
			using Flags      = Descriptor::Flags;

			enum { GET_ID = 8, OK = 0, UNSUPPORTED = 2, ID_BYTES = 20 };

			auto local = [&] (Descriptor const &d) {
				return ram.to_local_range({(char *)d.address(), d.length()}); };

			try {
				Descriptor const head = array.get(id);
				if (head.length() < 16 || !Flags::Next::get(head.flags()))
					throw Virtio_block_request::Invalid_request();

				uint32_t const type = *(uint32_t const *)local(head).start;

				/* the last descriptor of the chain takes the status */
				Index const second { head.next() };
				Index       last   { second };
				for (unsigned n = 0; Flags::Next::get(array.get(last).flags()); n++) {
					if (n >= Virtio_split_queue::MAX_SIZE)
						throw Virtio_block_request::Invalid_request();
					last = Index(array.get(last).next());
				}
				if (array.get(last).length() < 1
				 || !Flags::Write::get(array.get(last).flags()))
					throw Virtio_block_request::Invalid_request();

				uint8_t status = UNSUPPORTED;
				size_t  written = 1;

				if (type == GET_ID && Flags::Write::get(array.get(second).flags())
				 && Flags::Next::get(array.get(second).flags())) {
					Byte_range_ptr const data = local(array.get(second));
					size_t const n = min(data.num_bytes, (size_t)ID_BYTES);
					bzero(data.start, n);
					memcpy(data.start, _serial.string(), min(n, _serial.length() - 1));
					status   = OK;
					written += n;
				}

				*(uint8_t *)local(array.get(last)).start = status;
				_queue[REQUEST]->ack(id, written);
				_buffer_notification();
			} catch (...) {
				error("invalid block request ignored");
			}
		}

		void _notify(unsigned) override
		{
			auto lambda = [&] (Index             id,
			                   Descriptor_array &array,
			                   Ram              &ram)
			{
				try {
					new (_heap) Job(_block, _block_info, id, array, ram);
					_block.update_jobs(*this);
				} catch(Virtio_block_request::Invalid_request &) {
					_complete_other(id, array, ram);
				}
				return 0;
			};

			_queue[REQUEST]->notify(lambda);
		}

		enum Device_id { BLOCK = 2 };

		struct Configuration_area : Mmio_register
		{
			uint64_t capacity;

			/* capacity (8 bytes), size_max (4), seg_max (4) */
			Register read(Address_range& range,  Cpu&) override
			{
				if (range.start() == 0 && range.size() == 4)
					return capacity & 0xffffffff;

				if (range.start() == 4 && range.size() == 4)
					return capacity >> 32;

				if (range.start() == 8 && range.size() == 4)
					return 0;

				if (range.start() == 12 && range.size() == 4)
					return Virtio_block_request::SEG_MAX;

				throw Exception("Invalid read access of configuration area ",
				                range);
			}

			Configuration_area(Virtio_block_device &device, uint64_t capacity)
			:
				Mmio_register("Configuration_area", Mmio_register::RO,
				              0x100, 16, device.registers()),
				capacity(capacity) { }
		} _config_area{ *this, _block_info.block_count *
		                       (_block_info.block_size / 512) };

	public:

		Virtio_block_device(const char * const  name,
		                    const uint64_t      addr,
		                    const uint64_t      size,
		                    unsigned            irq,
		                    Cpu                &cpu,
		                    Mmio_bus           &bus,
		                    Ram                &ram,
		                    Virtio_device_list &list,
		                    Env                &env,
		                    Heap               &heap)
		: Virtio_device<Virtio_block_queue,1>(name, addr, size, irq,
		                                      cpu, bus, ram, list, BLOCK),
		  _heap(heap),
		  _block(env, &_block_alloc, BLOCK_BUFFER_SIZE, name),
		  _handler(cpu, env.ep(), *this, &Virtio_block_device::_block_signal),
		  _serial(name)
		{
			/*
			 * RO: a read-only disk is one for the guest too (it does not
			 * mount it read-write and write in vain)
			 */
			enum { VIRTIO_BLK_F_SEG_MAX = 1u << 2, VIRTIO_BLK_F_RO = 1u << 5 };
			_dev_feature.set(VIRTIO_BLK_F_SEG_MAX
			               | (_block_info.writeable ? 0 : VIRTIO_BLK_F_RO));

			_block.sigh(_handler);
		}


		/*****************************************************
		 ** Block::Connection::Update_jobs_policy interface **
		 *****************************************************/

		void produce_write_content(Job &job, off_t offset,
		                           char *dst, size_t length)
		{
			job.with_segments(offset, length, [&] (char const *seg, size_t n) {
				memcpy(dst, seg, n); dst += n; });
		}

		void consume_read_result(Job &job, off_t offset,
		                         char const *src, size_t length)
		{
			job.with_segments(offset, length, [&] (char *seg, size_t n) {
				memcpy(seg, src, n); src += n; });
		}

		void completed(Job &job, bool success)
		{
			job.done(*_queue[REQUEST], success);
			_buffer_notification();
			destroy(_heap, &job);
		}
};

#endif /* _VIRTIO_BLOCK_H_ */
