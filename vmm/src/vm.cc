/*
 * \brief  VMM example for ARMv8 virtualization
 * \author Stefan Kalkowski
 * \author Benjamin Lamowski
 * \date   2019-07-18
 */

/*
 * Copyright (C) 2019-2023 Genode Labs GmbH
 *
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#include <cpu/cache.h>

#include <fdt.h>
#include <vm.h>
#include <virtio_console.h>
#include <virtio_gpu_virgl.h>
#include <virtio_sound.h>
#include <virtio_net.h>
#include <virtio_block.h>
#include <virtio_gpu.h>
#include <virtio_input.h>
#include <virtio_gnss.h>
#include <virtio_media.h>
#include <virtio_mem.h>
#include <virtio_terminal_port.h>

using Vmm::Vm;

static constexpr Genode::Align AT_2MB = { .log2 = 21 };


Genode::Entrypoint & Vm::Cpu_entry::ep(unsigned i, Vm &vm)
{
	/*
	 * A vCPU runs on the CPU its entrypoint has when the vCPU is created.
	 * Each vCPU has an entrypoint of its own, the devices use the
	 * component's (upstream: vCPU 0 used the component's).
	 */
	Affinity::Location const location =
		vm._env.cpu().affinity_space().location_of_index(vm._config.cpu_first() + i);

	_ep.construct(vm._env, STACK_SIZE, "vcpu ep", location);
	return *_ep;
}


Vm::Cpu_entry::Cpu_entry(unsigned i, Vm &vm)
:
	cpu(vm, vm._vm, vm._bus, vm._gic, vm._env, vm._heap, ep(i, vm), i) { }


Genode::addr_t Vm::_initrd_offset() const
{
	return align_addr(KERNEL_OFFSET+_kernel_rom.size(), AT_2MB);
}


Genode::size_t Vm::_initrd_size() const
{
	return _initrd_rom.constructed() ? _initrd_rom->size() : 0UL;
}


Genode::addr_t Vm::_dtb_offset() const
{
	return align_addr(_initrd_offset() + _initrd_size(), AT_2MB);
}


void Vm::_load_kernel()
{
	memcpy((void*)(_ram.local_base() + KERNEL_OFFSET),
	       _kernel_rom.local_addr<void>(), _kernel_rom.size());
}


void Vm::_load_initrd()
{
	if (!_config.initrd())
		return;

	_initrd_rom.construct(_env, _config.initrd_name());
	memcpy((void*)(_ram.local_base() + _initrd_offset()),
	       _initrd_rom->local_addr<void>(), _initrd_size());
}


void Vm::_load_dtb()
{
	Fdt_generator fdt(_env, _heap, _ram.local_base() + _dtb_offset(), 1 << AT_2MB.log2);
	fdt.generate(_config, (void*)(_ram.guest_base() + _initrd_offset()),
	             _initrd_size());
}


Vmm::Cpu & Vm::boot_cpu()
{
	if (!_cpu_list.first()) {
		Cpu_entry * last = nullptr;
		for (unsigned i = 0; i < _config.cpu_count(); i++) {
			Cpu_entry * e = new (_heap) Cpu_entry(i, *this);
			_cpu_list.insert(e, last);
			last = e;
		}
	}

	return _cpu_list.first()->cpu;
}


Vm::Vm(Genode::Env &env, Heap &heap, Config &config)
:
	_env(env),
	_heap(heap),
	_config(config),
	_gic("Gic", GICD_MMIO_START, GICD_MMIO_SIZE,
	     config.cpu_count(), config.gic_version(), _vm, _bus, env),
	_uart("Pl011", PL011_MMIO_START, PL011_MMIO_SIZE,
	      PL011_IRQ, boot_cpu(), _bus, env),
	_rtc("Pl031", PL031_MMIO_START, PL031_MMIO_SIZE, _bus, env, config.rtc())
{
	_vm.attach(_vm_ram.cap(), RAM_START, Genode::Vm_session::Attach_attr {
		.offset     = 0,
		.size       = 0,
		.executable = true,
		.writeable  = true }).with_error(
			[] (auto) { error("Attaching of guest physical memory failed!"); });

	_config.for_each_virtio_device([&] (Config::Virtio_device const &dev) {
		switch (dev.type) {
		case Config::Virtio_device::CONSOLE:
			new (_heap)
				Virtio_console(dev.name.string(), (uint64_t)dev.mmio_start,
				               dev.mmio_size, dev.irq, boot_cpu(),
				               _bus, _ram, _device_list, env);
			return;
		case Config::Virtio_device::NET:
			new (_heap)
				Virtio_net(dev.name.string(), (uint64_t)dev.mmio_start,
				           dev.mmio_size, dev.irq, boot_cpu(), _bus, _ram,
				           _device_list, env);
			return;
		case Config::Virtio_device::BLOCK:
			new (_heap)
				Virtio_block_device(dev.name.string(), (uint64_t)dev.mmio_start,
				                    dev.mmio_size, dev.irq, boot_cpu(),
				                    _bus, _ram, _device_list, env, heap);
			return;
		case Config::Virtio_device::GPU:
			if (!_gui.constructed()) _gui.construct(env);
			if (dev.virgl) {
				new (_heap)
					Virtio_gpu_virgl_device(dev.name.string(), (uint64_t)dev.mmio_start,
					                        dev.mmio_size, dev.irq, boot_cpu(),
					                        _bus, _ram, _device_list, env, heap,
					                        _shared_buffers, *_gui, Gui::Area(dev.width, dev.height),
					                        dev.refresh);
				return;
			}
			new (_heap)
				Virtio_gpu_device(dev.name.string(), (uint64_t)dev.mmio_start,
				                    dev.mmio_size, dev.irq, boot_cpu(),
				                    _bus, _ram, _device_list, env,
				                    heap, _vm_ram, *_gui,
				                    Gui::Area(dev.width, dev.height));
			return;
		case Config::Virtio_device::SOUND:
			new (_heap)
				Virtio_sound(dev.name.string(), (uint64_t)dev.mmio_start,
				             dev.mmio_size, dev.irq, boot_cpu(), _bus, _ram,
				             _device_list, env, heap);
			return;
		case Config::Virtio_device::GNSS:
			new (_heap)
				Virtio_gnss(dev.name.string(), (uint64_t)dev.mmio_start,
				            dev.mmio_size, dev.irq, boot_cpu(),
				            _bus, _ram, _device_list, env);
			return;
		case Config::Virtio_device::PORT:
			new (_heap)
				Virtio_terminal_port(dev.name.string(), (uint64_t)dev.mmio_start,
				                     dev.mmio_size, dev.irq, boot_cpu(),
				                     _bus, _ram, _device_list, env);
			return;
		case Config::Virtio_device::MEDIA:
			new (_heap)
				Virtio_media(dev.name.string(), (uint64_t)dev.mmio_start,
				             dev.mmio_size, dev.irq, boot_cpu(), _bus, _ram,
				             _device_list, env, heap, _vm, _shared_buffers);
			return;
		case Config::Virtio_device::MEM:
			if (_extra_ram.constructed())
				new (_heap)
					Virtio_mem(dev.name.string(), (uint64_t)dev.mmio_start,
					           dev.mmio_size, dev.irq, boot_cpu(), _bus, _ram,
					           _device_list, env, *_extra_ram);
			return;
		case Config::Virtio_device::INPUT:
		{
			if (!_gui.constructed()) _gui.construct(env);
			new (_heap)
				Virtio_input_device(dev.name.string(), (uint64_t)dev.mmio_start,
				                    dev.mmio_size, dev.irq, boot_cpu(),
				                    _bus, _ram, _device_list, env,
				                    heap, *_gui, Gui::Area(dev.width, dev.height),
				                    dev.touch, dev.focus_sleep);
			return;
		}
		default:
			return;
		};
	});

	_load_kernel();
	_load_initrd();
	_load_dtb();

	/*
	 * The guest starts with its MMU and caches off and reads the memory
	 * directly, the VMM wrote the kernel, initrd and DTB through its cached
	 * mapping: clean them to the point of coherency (needed on the phone,
	 * not on Qemu)
	 */
	Genode::cache_clean_invalidate_data(_ram.local_base() + KERNEL_OFFSET,
	                                    _dtb_offset() + (1 << AT_2MB.log2)
	                                    - KERNEL_OFFSET);

	Genode::log("Start virtual machine ...");

	boot_cpu().set_ready();
};


Vm::~Vm()
{
	while (_cpu_list.first())    destroy(_heap, _cpu_list.first());
	while (_device_list.first()) destroy(_heap, _device_list.first());
}
