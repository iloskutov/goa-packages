/*
 * \brief  Launcher of a VM: the VMM and its disks as a VM's description says
 * \author Ivan Loskutov
 * \date   2026-11-28
 *
 * Reads the description of a VM, the file 'vm' of the file system 'vm'
 * (README), and runs in a sandbox (Genode's sandbox library): 'fs_rom'
 * for the kernel and initrd files, a 'vfs_block' per disk, 'log_terminal'
 * for the consoles, and the VMM with the matching config. A changed
 * description restarts them all. If the VMM asks for more RAM (GPU memory
 * of the guest), the launcher passes it on, and the request to its parent.
 */

/*
 * SPDX-License-Identifier: MIT
 */

/* Genode includes */
#include <base/attached_rom_dataspace.h>
#include <base/component.h>
#include <base/heap.h>
#include <os/vfs.h>
#include <sandbox/sandbox.h>
#include <util/string.h>

namespace Vm_launcher {

	using namespace Genode;

	using Name = String<64>;
	using Text = String<256>;

	struct Main;
}


struct Vm_launcher::Main : Sandbox::State_handler
{
	Env &_env;

	Heap _heap { _env.ram(), _env.rm() };

	Attached_rom_dataspace _config { _env, "config" };

	/* the launcher's own VFS: the file system 'vm' (config 'vfs') */
	Root_directory _root = _config.node().with_sub_node("vfs",
		[&] (Node const &vfs) -> Root_directory { return { _env, _heap, vfs }; },
		[&] ()                -> Root_directory { return { _env, _heap, Node() }; });

	Directory::Path const _description_path {
		_config.node().attribute_value("description", Directory::Path("/vm/vm")) };

	Watch_handler<Main> _watch {
		_env.ep(), _root, _description_path, *this, &Main::_handle_description };

	Sandbox _sandbox { _env, *this };

	/* RAM of the launcher itself and of the children beside the VMM */
	enum : uint64_t { OWN_RAM = 16ull << 20, ROM_RAM = 32ull << 20,
	                  DISK_RAM = 12ull << 20, CONSOLE_RAM = 2ull << 20 };

	/* the RAM of the install, and what the parent granted later */
	uint64_t _ram_quota = _env.pd().stats().ram.limit.value;

	/* a request for more was sent to the parent and is not answered yet */
	bool _ram_requested = false;

	/* least amount the VMM's quota is raised by */
	enum : uint64_t { RAM_STEP = 64ull << 20 };

	Signal_handler<Main> _resource_avail_handler {
		_env.ep(), *this, &Main::_handle_resource_avail };

	void _handle_resource_avail()
	{
		_ram_requested = false;
		handle_sandbox_state();
	}

	/* bumped with each description, restarts the children */
	unsigned _version = 0;

	/* the description in use, kept for the config of the sandbox */
	Constructible<File_content> _description { };

	void _handle_description()
	{
		_description.destruct();
		try {
			_description.construct(_heap, _root, _description_path,
			                       File_content::Limit { 64*1024 });
		}
		catch (...) {
			warning("no description ", _description_path);
		}
		_version++;
		_apply();
	}

	void _apply()
	{
		Generated_node(_heap, 64*1024, "config", [&] (Generator &g) {
			_generate(g); }
		).node.with_result(
			[&] (Node const &config) { _sandbox.apply_config(config); },
			[&] (auto) { error("sandbox config too large"); });
	}

	/* the file system a disk or a file of the description is on */
	static Name _fs(Node const &node) {
		return node.attribute_value("fs", Name("vm")); }

	/* ROM label of a kernel or initrd file: '<fs>/<file>', served by 'rom_<fs>' */
	static Text _rom_label(Node const &node) {
		return { _fs(node), "/", node.attribute_value("file", Text()) }; }

	/* whether 'fn' is called with a valid description */
	void _with_description(auto const &fn) const
	{
		if (!_description.constructed())
			return;

		_description->node([&] (Node const &vm) {
			if (!vm.has_type("vm")) {
				error(_description_path, ": no 'vm' node");
				return;
			}
			bool kernel = false;
			vm.with_optional_sub_node("kernel", [&] (Node const &k) {
				kernel = k.has_attribute("file"); });
			if (!kernel) {
				error(_description_path, ": no kernel file");
				return;
			}
			fn(vm);
		});
	}

	void _generate_parent_provides(Generator &g) const
	{
		g.node("parent-provides", [&] {
			static char const * const services[] {
				"ROM", "PD", "RM", "CPU", "LOG", "Timer", "VM", "File_system",
				"Gui", "Gpu", "Nic", "Rtc", "Event", "Play", "Record", "Report",
				"Terminal", "Vdec" };
			for (char const *s : services)
				g.node("service", [&] { g.attribute("name", s); }); });
	}

	/* the file systems of the kernel and initrd files, each once */
	static void _for_each_rom_fs(Node const &vm, auto const &fn)
	{
		Name seen[8] { };
		unsigned count = 0;
		auto visit = [&] (Node const &node) {
			Name const fs = _fs(node);
			for (unsigned i = 0; i < count; i++)
				if (seen[i] == fs) return;
			if (count < 8) { seen[count++] = fs; fn(fs); }
		};
		vm.for_each_sub_node([&] (Node const &node) {
			if (node.has_type("kernel") || node.has_type("initrd"))
				visit(node); });
	}

	/* route of a session to the file system 'fs' of the parent */
	static void _gen_fs_route(Generator &g, Name const &fs)
	{
		g.node("service", [&] {
			g.attribute("name", "File_system");
			g.attribute("label_prefix", Text(fs, " ->"));
			g.node("parent", [&] { g.attribute("label", Text(fs, " -> /")); });
		});
	}

	/* 'fs_rom' of the file system 'fs': its files as ROMs, by file name */
	void _gen_rom(Generator &g, Name const &fs) const
	{
		g.node("start", [&] {
			g.attribute("name", Name("rom_", fs));
			g.attribute("caps", 100);
			g.attribute("ram", Text(uint64_t(_config.node().attribute_value("rom_ram",
			                                                            Number_of_bytes(ROM_RAM)))));
			g.attribute("version", _version);
			g.node("binary", [&] { g.attribute("name", "fs_rom"); });
			g.node("provides", [&] { g.node("service", [&] { g.attribute("name", "ROM"); }); });
			g.node("route", [&] {
				g.node("service", [&] {
					g.attribute("name", "File_system");
					g.node("parent", [&] { g.attribute("label", Text(fs, " -> /")); }); });
				g.node("any-service", [&] { g.node("parent"); }); });
		});
	}

	/* route of the VMM's ROM of a kernel or initrd file to its 'fs_rom' */
	static void _gen_file_route(Generator &g, Node const &file)
	{
		g.node("service", [&] {
			g.attribute("name", "ROM");
			g.attribute("label", _rom_label(file));
			g.node("child", [&] {
				g.attribute("name", Name("rom_", _fs(file)));
				g.attribute("label", file.attribute_value("file", Text())); }); });
	}

	void _gen_disk(Generator &g, Node const &disk) const
	{
		Name const name = disk.attribute_value("name", Name());
		Name const fs   = _fs(disk);
		bool const rw   = disk.attribute_value("writeable", false);

		g.node("start", [&] {
			g.attribute("name", Name("disk_", name));
			g.attribute("caps", 100);
			g.attribute("ram", Text(uint64_t(DISK_RAM)));
			g.attribute("version", _version);
			g.node("binary", [&] { g.attribute("name", "vfs_block"); });
			g.node("provides", [&] { g.node("service", [&] { g.attribute("name", "Block"); }); });
			g.node("config", [&] {
				g.node("vfs", [&] {
					g.node("fs", [&] {
						g.attribute("label", Text(fs, " -> /"));
						/*
						 * A packet carries half the buffer: with the
						 * default of 128 KiB, a read of 1 MiB took 16
						 * round trips to the file system (33 instead of
						 * 144 MiB/s on the phone)
						 */
						g.attribute("buffer_size", "4M");
						g.attribute("writeable", rw ? "yes" : "no"); }); });
				g.node("default-policy", [&] {
					g.attribute("file", Text("/", disk.attribute_value("file", Text())));
					g.attribute("block_size", 512);
					g.attribute("writeable", rw ? "yes" : "no"); });
			});
			g.node("route", [&] {
				_gen_fs_route(g, fs);
				g.node("any-service", [&] { g.node("parent"); }); });
		});
	}

	void _gen_console(Generator &g) const
	{
		g.node("start", [&] {
			g.attribute("name", "console");
			g.attribute("caps", 100);
			g.attribute("ram", Text(uint64_t(CONSOLE_RAM)));
			g.attribute("version", _version);
			g.node("binary", [&] { g.attribute("name", "log_terminal"); });
			g.node("provides", [&] { g.node("service", [&] { g.attribute("name", "Terminal"); }); });
			g.node("route", [&] { g.node("any-service", [&] { g.node("parent"); }); });
		});
	}

	/* virtio devices of the description, as the VMM's 'virtio_device' nodes */
	static void _gen_devices(Generator &g, Node const &vm)
	{
		auto device = [&] (Node const &node, char const *type) {
			g.node("virtio_device", [&] {
				g.attribute("name", node.attribute_value("name", Name()));
				g.attribute("type", type);
				static char const * const attrs[] { "width", "height", "virgl", "refresh", "touch",
				                                     "focus_sleep" };
				for (char const *attr : attrs)
					if (node.has_attribute(attr))
						g.attribute(attr, node.attribute_value(attr, Name()));
			});
		};
		vm.for_each_sub_node([&] (Node const &node) {
			if (node.has_type("disk"))    device(node, "block");
			if (node.has_type("console")) device(node, "console");
			if (node.has_type("net"))     device(node, "net");
			if (node.has_type("gpu"))     device(node, "gpu");
			if (node.has_type("input"))   device(node, "input");
			if (node.has_type("sound"))   device(node, "sound");
			if (node.has_type("gnss"))    device(node, "gnss");
			if (node.has_type("port"))    device(node, "port");
			if (node.has_type("media"))   device(node, "media");
		});
	}

	static Number_of_bytes _guest_ram(Node const &vm) {
		return vm.attribute_value("ram", Number_of_bytes(512*1024*1024)); }

	uint64_t _vmm_ram(Node const &vm) const
	{
		Number_of_bytes const ram      = _guest_ram(vm);
		Number_of_bytes const min_overhead = _config.node().attribute_value("vmm_ram",
		                                                                Number_of_bytes(128*1024*1024));

		/*
		 * The VMM gets the RAM of the install that the launcher and the
		 * other children do not need: its Mesa (virgl) and the GPU buffers
		 * of the guest's contexts come from it, not only the guest's RAM
		 */
		uint64_t others = OWN_RAM + CONSOLE_RAM;
		_for_each_rom_fs(vm, [&] (Name const &) {
			others += _config.node().attribute_value("rom_ram", Number_of_bytes(ROM_RAM)); });
		vm.for_each_sub_node("disk", [&] (Node const &) { others += DISK_RAM; });

		uint64_t const overhead = max(uint64_t(min_overhead),
		                              _ram_quota > others + ram ? _ram_quota - others - ram : 0);
		return ram + overhead;
	}

	void _gen_vmm(Generator &g, Node const &vm) const
	{
		g.node("start", [&] {
			g.attribute("name", "vmm");
			g.attribute("caps", _config.node().attribute_value("vmm_caps", 4000U));
			g.attribute("ram", Text(_vmm_ram(vm)));
			g.attribute("version", _version);
			g.node("config", [&] {
				vm.with_optional_sub_node("kernel", [&] (Node const &k) {
					g.attribute("kernel_rom", _rom_label(k)); });
				vm.with_optional_sub_node("initrd", [&] (Node const &i) {
					g.attribute("initrd_rom", _rom_label(i)); });
				g.attribute("ram_size", Text(uint64_t(_guest_ram(vm))));
				g.attribute("cpu_count", vm.attribute_value("cpus", 1U));
				g.attribute("cpu_first", vm.attribute_value("first_cpu", 0U));
				g.attribute("cpu_type", vm.attribute_value("cpu_type", Name("arm,cortex-a53")));
				g.attribute("gic_version", vm.attribute_value("gic_version", 3U));
				vm.with_optional_sub_node("cmdline", [&] (Node const &c) {
					g.attribute("bootargs", c.attribute_value("value", String<1024>())); });
				if (vm.has_sub_node("rtc"))
					g.attribute("rtc", "yes");
				if (vm.has_attribute("exit_stats_s"))
					g.attribute("exit_stats_s", vm.attribute_value("exit_stats_s", 0U));
				g.node("vfs", [&] {
					g.node("dir", [&] {
						g.attribute("name", "dev");
						g.node("log");
						g.node("jitterentropy", [&] { g.attribute("name", "random"); }); }); });
				vm.for_each_sub_node("env", [&] (Node const &e) {
					g.node("env", [&] {
						using Value = String<256>;
						g.attribute("key",   e.attribute_value("key",   Value()));
						g.attribute("value", e.attribute_value("value", Value())); }); });
				g.node("libc", [&] {
					g.attribute("stdout", "/dev/log");
					g.attribute("stderr", "/dev/log");
					g.attribute("rng",    "/dev/random"); });
				_gen_devices(g, vm);
			});
			g.node("route", [&] {
				vm.for_each_sub_node("disk", [&] (Node const &disk) {
					Name const name = disk.attribute_value("name", Name());
					g.node("service", [&] {
						g.attribute("name", "Block");
						g.attribute("label", name);
						g.node("child", [&] { g.attribute("name", Name("disk_", name)); }); }); });
				vm.with_optional_sub_node("kernel", [&] (Node const &k) { _gen_file_route(g, k); });
				vm.with_optional_sub_node("initrd", [&] (Node const &i) { _gen_file_route(g, i); });
				/* a port is a Terminal session of the launcher's */
				vm.for_each_sub_node("port", [&] (Node const &port) {
					Name const name = port.attribute_value("name", Name());
					g.node("service", [&] {
						g.attribute("name", "Terminal");
						g.attribute("label", name);
						g.node("parent", [&] { g.attribute("label", name); }); }); });
				/* the consoles and the VMM's 'earlycon' */
				g.node("service", [&] {
					g.attribute("name", "Terminal");
					g.node("child", [&] { g.attribute("name", "console"); }); });
				g.node("any-service", [&] { g.node("parent"); });
			});
		});
	}

	void _generate(Generator &g) const
	{
		_generate_parent_provides(g);

		g.node("default-route", [&] { g.node("any-service", [&] { g.node("parent"); }); });

		g.node("report", [&] {
			g.attribute("child_ram",  "yes");
			g.attribute("child_caps", "yes"); });

		_with_description([&] (Node const &vm) {
			_for_each_rom_fs(vm, [&] (Name const &fs) { _gen_rom(g, fs); });
			vm.for_each_sub_node("disk", [&] (Node const &disk) { _gen_disk(g, disk); });
			_gen_console(g);
			_gen_vmm(g, vm);
		});
	}

	/**
	 * Raise the VMM's quota by what it requests, once the launcher has it
	 */
	void _handle_vmm_request(Node const &ram)
	{
		uint64_t const requested = ram.attribute_value("requested", Number_of_bytes()),
		               wanted    = ram.attribute_value("assigned",  Number_of_bytes()) + requested,
		               avail     = _env.pd().stats().ram.avail().value;

		uint64_t granted = 0;
		_with_description([&] (Node const &vm) { granted = _vmm_ram(vm); });

		if (!granted || granted >= wanted)
			return;   /* on its way */

		uint64_t const missing = max(wanted - granted, uint64_t(RAM_STEP));

		if (avail < missing + OWN_RAM/2) {
			if (_ram_requested)
				return;
			_ram_requested = true;
			_env.parent().resource_request(Parent::Resource_args(
				String<64>("ram_quota=", missing + OWN_RAM/2 - avail).string()));
			return;
		}
		_ram_quota += missing;
		_apply();
	}

	/**
	 * Sandbox::State_handler
	 *
	 * Another child that asks for more RAM or caps than its start node has
	 * waits forever: tell which one, once per request.
	 */
	void handle_sandbox_state() override
	{
		Generated_node(_heap, 16*1024, "state", [&] (Generator &g) {
			_sandbox.generate_state_report(g); }
		).node.with_result(
			[&] (Node const &state) {
				state.for_each_sub_node("child", [&] (Node const &child) {
					Name const name = child.attribute_value("name", Name());
					static char const * const types[] { "ram", "caps" };
					for (char const *type : types)
						child.with_optional_sub_node(type, [&] (Node const &node) {
							if (!node.has_attribute("requested"))
								return;
							if (name == "vmm" && type == types[0])
								_handle_vmm_request(node);
							else
								warning(name, " waits for more ", type, ": requested ",
								        node.attribute_value("requested", Name()),
								        ", has ", node.attribute_value("quota", Name())); }); }); },
			[&] (auto) { });
	}

	Main(Env &env) : _env(env)
	{
		_env.parent().resource_avail_sigh(_resource_avail_handler);
		_apply();
	}
};


void Component::construct(Genode::Env &env) { static Vm_launcher::Main main(env); }
