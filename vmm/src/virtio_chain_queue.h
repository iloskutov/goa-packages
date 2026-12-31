/*
 * \brief  Split queue of chains that are answered later and out of the
 *         notification, for the virgl, sound, and media devices
 * \author Ivan Loskutov
 * \date   2026-11-18
 */

/*
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _VIRTIO_CHAIN_QUEUE_H_
#define _VIRTIO_CHAIN_QUEUE_H_

#include <virtio_device.h>

namespace Vmm { class Virtio_chain_queue; }


class Vmm::Virtio_chain_queue : public Virtio_split_queue
{
	private:

		Ring_index _used_idx {};

	public:

		using Virtio_split_queue::Virtio_split_queue;
		using Index = Descriptor_index;

		/* call 'fn(head)' for each new chain of the avail ring */
		void for_each_new(auto const &fn)
		{
			memory_barrier();
			Ring_index const avail = _avail.current();
			memory_barrier();  /* no entry is read before the index */
			for (; _cur_idx != avail; _cur_idx.inc())
				fn(_avail.get(_cur_idx));
		}

		/* walk a chain: 'fn(local range, device-writable)' */
		void for_each_buffer(Index head, auto const &fn)
		{
			Index idx = head;
			for (unsigned n = 0; n < MAX_SIZE; n++) {
				Descriptor d = _descriptors.get(idx);
				fn(_ram.to_local_range({(char *)d.address(), d.length()}),
				   Descriptor::Flags::Write::get(d.flags()) != 0);
				if (!Descriptor::Flags::Next::get(d.flags()))
					return;
				idx = Index(d.next());
			}
		}

		void complete(Index head, size_t written)
		{
			_used.add(_used_idx, head, written);
			_used_idx.inc();
			memory_barrier();  /* the guest sees the entry before the index */
			_used.write<Used_queue::Idx>(_used_idx.idx());
			memory_barrier();
		}

		bool inject_irq() { return _avail.inject_irq(); }
};

#endif /* _VIRTIO_CHAIN_QUEUE_H_ */
