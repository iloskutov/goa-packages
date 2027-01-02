/*
 * \brief  Guest RAM that comes and goes in blocks (virtio-mem)
 * \author Ivan Loskutov
 * \date   2027-01-02
 *
 * Each block is a RAM dataspace of its own, attached to the VM and freed
 * again. The VMM sees the fixed RAM and the blocks next to each other in
 * one managed dataspace, as the guest does: a buffer of the guest may
 * cross from one into the other.
 */

/*
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _EXTRA_RAM_H_
#define _EXTRA_RAM_H_

#include <base/attached_dataspace.h>
#include <base/env.h>
#include <region_map/client.h>
#include <rm_session/connection.h>
#include <vm_session/connection.h>

#include <board_base.h>
#include <mem_blocks.h>

namespace Vmm { class Extra_ram; }


class Vmm::Extra_ram : Genode::Noncopyable
{
	public:

		using size_t = Genode::size_t;
		using addr_t = Genode::addr_t;

		/* Linux gives back no less than the largest block of its allocator */
		enum : size_t { BLOCK_SIZE = 4ul << 20, ALIGN = 128ul << 20 };

		/* the guest's hotplug wants the range aligned to its memory sections */
		static size_t offset(size_t ram_size) {
			return Genode::align_addr(ram_size, Genode::Align { .log2 = 27 }); }

	private:

		Genode::Env           &_env;
		Genode::Vm_connection &_vm;
		size_t           const _offset;
		Mem_blocks             _blocks;

		Genode::Rm_connection     _rm     { _env };
		Genode::Region_map_client _map    { _rm.create(_offset + size_t(_blocks.size())) };
		Genode::Attached_dataspace _local { _env.rm(), _map.dataspace() };

		Genode::Ram_dataspace_capability _ds[Mem_blocks::MAX] { };

		bool _attach_local(Genode::Dataspace_capability ds, addr_t at)
		{
			using Error = Genode::Region_map::Attach_error;
			for (;;) {
				bool retry = false;
				bool const ok = _map.attach(ds, {
					.size       = { },  .offset    = { },
					.use_at     = true, .at        = at,
					.executable = { },  .writeable = true
				}).convert<bool>(
					[&] (Genode::Region_map::Range) { return true; },
					[&] (Error e) {
						if (e == Error::OUT_OF_RAM)  { _rm.upgrade_ram(8*1024); retry = true; }
						if (e == Error::OUT_OF_CAPS) { _rm.upgrade_caps(2);     retry = true; }
						return false; });
				if (!retry)
					return ok;
			}
		}

	public:

		Extra_ram(Genode::Env &env, Genode::Vm_connection &vm,
		          Genode::Ram_dataspace_capability fixed, size_t ram_size, size_t size)
		:
			_env(env), _vm(vm), _offset(offset(ram_size)),
			_blocks(RAM_START + _offset, size, BLOCK_SIZE)
		{
			if (!_attach_local(fixed, 0))
				Genode::error("extra RAM: cannot attach the fixed RAM");
		}

		~Extra_ram() { unplug({ 0, _blocks.count }); }

		Mem_blocks const &blocks() const { return _blocks; }

		char *local_base() { return _local.local_addr<char>(); }

		/* of the guest's RAM from its start */
		bool accessible(size_t offset, size_t num_bytes) const {
			return offset >= _offset && _blocks.accessible(offset - _offset, num_bytes); }

		/**
		 * Plug the blocks of 'range', all or none
		 *
		 * The caller checked that there is RAM for them: an allocation
		 * beyond the quota waits for the parent, and the vCPU with it.
		 */
		bool plug(Mem_blocks::Range const range)
		{
			for (unsigned i = range.first; i < range.first + range.count; i++) {
				size_t const offset = size_t(i)*BLOCK_SIZE;

				bool const ok = _env.ram().try_alloc(BLOCK_SIZE).convert<bool>(
					[&] (Genode::Ram::Allocation &a) {
						a.deallocate = false;
						_ds[i] = a.cap;
						return true; },
					[&] (Genode::Ram::Error) { return false; });

				if (ok) {
					_blocks.set(i, true);
					if (_attach_local(_ds[i], _offset + offset)
					 && _vm.attach(_ds[i], _blocks.base + offset, {
							.offset     = 0,
							.size       = 0,
							.executable = true,
							.writeable  = true }).ok())
						continue;
				}
				Genode::warning("extra RAM: cannot plug block ", i);
				unplug({ range.first, i - range.first + 1 });
				return false;
			}
			return true;
		}

		/* blocks that are not plugged are skipped */
		void unplug(Mem_blocks::Range const range)
		{
			for (unsigned i = range.first; i < range.first + range.count; i++) {
				if (!_blocks.plugged(i))
					continue;
				size_t const offset = size_t(i)*BLOCK_SIZE;

				_blocks.set(i, false);
				_vm.detach(_blocks.base + offset, BLOCK_SIZE);
				_map.detach(_offset + offset);
				_env.ram().free(_ds[i]);
				_ds[i] = { };
			}
		}
};

#endif /* _EXTRA_RAM_H_ */
