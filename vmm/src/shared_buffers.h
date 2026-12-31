/*
 * \brief  Guest memory of GPU resources, shared among devices by UUID
 * \author Ivan Loskutov
 * \date   2026-12-28
 *
 * The GPU device registers the guest pages of its resources. A resource the
 * guest exports as DMABUF has a UUID (VIRTIO_GPU_F_RESOURCE_UUID), by which
 * the guest names it to another device.
 */

/*
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _SHARED_BUFFERS_H_
#define _SHARED_BUFFERS_H_

#include <base/heap.h>
#include <base/mutex.h>
#include <util/avl_tree.h>

namespace Vmm { class Shared_buffers; }


class Vmm::Shared_buffers
{
	public:

		/* the serial number tells resources apart that had the same ID */
		struct Uuid { Genode::uint64_t serial, id; };

		/* as 'iovec' */
		struct Range { char *start; Genode::size_t size; };

	private:

		struct Buffer : Genode::Avl_node<Buffer>
		{
			Uuid         const uuid;
			Range const *const ranges;
			unsigned     const count;

			Buffer(Uuid uuid, Range const *ranges, unsigned count)
			: uuid(uuid), ranges(ranges), count(count) { }

			Buffer(Buffer const &) = delete;
			Buffer &operator = (Buffer const &) = delete;

			bool higher(Buffer *b) { return b->uuid.id > uuid.id; }

			Buffer *find(Genode::uint64_t id)
			{
				if (id == uuid.id) return this;
				Buffer * const b = child(id > uuid.id);
				return b ? b->find(id) : nullptr;
			}
		};

		Genode::Heap             &_heap;
		Genode::Mutex             _mutex   { };
		Genode::Avl_tree<Buffer>  _buffers { };
		Genode::uint64_t          _serial  { 0 };

		Buffer *_find(Genode::uint64_t id) {
			return _buffers.first() ? _buffers.first()->find(id) : nullptr; }

	public:

		Shared_buffers(Genode::Heap &heap) : _heap(heap) { }

		/* 'ranges' stay valid until 'remove' */
		void add(Genode::uint32_t id, Range const *ranges, unsigned count)
		{
			Genode::Mutex::Guard guard(_mutex);
			_buffers.insert(new (_heap) Buffer({ ++_serial, id }, ranges, count));
		}

		void remove(Genode::uint32_t id)
		{
			Genode::Mutex::Guard guard(_mutex);
			if (Buffer * const b = _find(id)) {
				_buffers.remove(b);
				destroy(_heap, b);
			}
		}

		void with_uuid(Genode::uint32_t id, auto const &fn)
		{
			Genode::Mutex::Guard guard(_mutex);
			if (Buffer const * const b = _find(id)) fn(b->uuid);
		}

		/* the same by ID, for the thread that calls 'add' and 'remove' */
		void with_own_ranges(Genode::uint32_t id, auto const &fn)
		{
			if (Buffer const * const b = _find(id)) fn(b->ranges, b->count);
		}

		/* call 'fn' with the ranges, the buffer stays while it runs */
		void with_ranges(Uuid const &uuid, auto const &fn)
		{
			Genode::Mutex::Guard guard(_mutex);
			Buffer const * const b = _find(uuid.id);
			if (b && b->uuid.serial == uuid.serial) fn(b->ranges, b->count);
		}
};

#endif /* _SHARED_BUFFERS_H_ */
