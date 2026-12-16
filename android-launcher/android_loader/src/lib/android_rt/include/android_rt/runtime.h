/*
 * \brief  bionic-ABI runtime of the Android loader
 * \author Ivan Loskutov
 * \date   2026-09-25
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _ANDROID_RT__RUNTIME_H_
#define _ANDROID_RT__RUNTIME_H_

#include <android_elf/linker.h>
#include <android_rt/chardev_ioctl.h>
#include <util/interface.h>

namespace Genode { struct Env; class Allocator; }

namespace Android_rt {

	class Overrides;

	/**
	 * One symbol the runtime exports under its bionic name
	 */
	struct Export { char const *name; void *addr; };

	struct Export_group { Export const *exports; unsigned count; };

	/* groups, one per sym_*.cc */
	Export_group stdio_exports();
	Export_group log_exports();
	Export_group string_exports();
	Export_group thread_exports();
	Export_group file_exports();
	Export_group prop_exports();
	Export_group dl_exports();
	Export_group locale_exports();
	Export_group system_exports();
	Export_group fortify_exports();
	Export_group parcel_exports();
	Export_group binder_exports();
	Export_group signal_exports();
	Export_group platform_exports();
	Export_group unwind_exports();
	Export_group ril_exports();
	Export_group math_exports();

	/**
	 * Initial system properties from a 'getprop' dump ("[name]: [value]")
	 */
	void load_properties_file(char const *path);

	/**
	 * Network interfaces reported besides lo: <prefix>0..<prefix><count-1>
	 */
	void set_net_interfaces(char const *prefix, unsigned count);

	/**
	 * The reported interfaces: their number (with lo), the 1-based index of
	 * a name as if_nametoindex gives it (0: none), the name of an index
	 * (nullptr: none)
	 */
	unsigned    net_interface_count();
	unsigned    net_interface_index(char const *name);
	char const *net_interface_name(unsigned index);

	/**
	 * Linker and memory of the running program (valid after start_program)
	 */
	Android_elf::Linker &linker();
	Android_elf::Memory &memory();
	Overrides           &overrides();

	/**
	 * The 16 random bytes of the auxiliary vector (AT_RANDOM), filled by
	 * start_program
	 */
	unsigned char const *at_random();

	/**
	 * Holds the lock of dlopen and dlsym, which guards the linker's objects
	 *
	 * The lock is recursive. It is taken before the one of the thread
	 * blocks, never the other way round.
	 */
	struct Dl_guard
	{
		Dl_guard();
		~Dl_guard();

		Dl_guard(Dl_guard const &) = delete;
		Dl_guard &operator = (Dl_guard const &) = delete;
	};

	/**
	 * bionic thread block of a new thread: TLS images copied, canary set
	 *
	 * \return thread pointer to load into tpidr_el0
	 */
	uint8_t *create_thread_block();

	/**
	 * Give the block of a thread that ends to the next thread
	 *
	 * \param tp  the thread's block, nullptr for the calling thread's
	 */
	void release_thread_block(uint8_t *tp);

	/**
	 * Copy the TLS images of objects [first, count) into every thread block
	 */
	void init_tls_of_new_objects(unsigned first);

	void set_tp(void *tp);

	/**
	 * Thread of the runtime itself that may run Android code (own bionic
	 * thread block), e.g. the binder dispatcher
	 */
	void start_thread(void *(*fn)(void *), void *arg);

	/**
	 * The calling thread's bionic errno
	 */
	int *errno_location();

	/**
	 * Store Genode libc's errno (FreeBSD numbering) as Linux errno
	 */
	void set_errno_from_libc();
	void set_errno(int linux_errno);

	/**
	 * Genode environment for sessions opened by the runtime (binder)
	 */
	void init_genode(Genode::Env &);

	/**
	 * Announce the Android_binder service (instances added by the program)
	 */
	void export_binder_service();

	/**
	 * Name a service instance that does not exist in this system, as one
	 * missing from Android's VINTF manifest: isDeclared() is false, and
	 * waitForService() returns null at once (loader config
	 * <undeclared_service name="..."/>)
	 */
	void add_undeclared_service(char const *instance);

	/**
	 * Name a named pipe of the VFS: stat reports it as a fifo, which a VFS
	 * file type cannot express (loader config <fifo path="..."/>)
	 */
	void add_fifo(char const *path, char const *label);

	/**
	 * Name at the Android_fifo broker of a fifo with a label (not in the
	 * VFS), nullptr for other paths
	 */
	char const *fifo_label(char const *path);

	/**
	 * Log every binder transaction and callback-ring push as
	 * 'binder-trace' lines (loader config <binder trace="yes"/>)
	 */
	void binder_trace(bool);

	/**
	 * Use the Android_property service instead of a process-local table
	 * (loader config <property_service/>); call after init_genode
	 *
	 * \return false if the session cannot be opened or its table does not
	 *         match (an error is logged)
	 */
	bool use_property_service();

	/**
	 * Initial system property (from the loader config)
	 */
	void set_property(char const *name, char const *value);

	/**
	 * Log constructor progress and program entry (config verbose="yes")
	 */
	void verbose(bool);

	/**
	 * Log every operation on a runtime descriptor (config trace_io="yes")
	 */
	void trace_io(bool);
	bool tracing_io();

	/**
	 * Lowest Android log priority written to the Genode log (config
	 * log_level="verbose|debug|info|warn|error", default: all)
	 *
	 * On the device every log line goes out synchronously over the
	 * 115200-baud UART; a chatty vendor daemon (rild: ~2.7 MB per run)
	 * spends seconds blocked in its own logging.
	 */
	void log_level(int min_priority);

	/**
	 * argv[0] of the program
	 */
	char const *program_name();

	/**
	 * Initial environment (argv/envp of the program)
	 */
	void set_environment(char const * const *envp);


	/**
	 * Run the loaded program on the calling thread (never returns)
	 *
	 * Sets up the bionic TLS block, runs all constructors in dependency
	 * order and enters the program's _start with a Linux-style argument
	 * block on this thread's stack.
	 *
	 * The stack-guard canary and the bytes of AT_RANDOM come from the libc's
	 * random device ('rng' of its config). Without one, the program does not
	 * start: bionic code takes these values as secret.
	 */
	[[noreturn]] void start_program(Android_elf::Linker &, Android_elf::Memory &,
	                                Overrides &, int argc, char const * const *argv,
	                                char const * const *envp);

	/**
	 * Write out buffered stdout/stderr lines
	 */
	void flush_stdio();

	/**
	 * Terminate the program: atexit handlers, fini arrays, then exit
	 */
	[[noreturn]] void exit_program(int status);

	/**
	 * Attributes of the loader's <profile> node, for the profile's config_attr
	 */
	struct Profile_config : Genode::Interface
	{
		virtual int attr(char const *name, char *buf, unsigned len) = 0;
	};

	/**
	 * Load the profile library and run its android_profile_init
	 *
	 * \return false if it cannot be loaded or rejects the API
	 */
	bool load_profile(Genode::Env &, Genode::Allocator &, char const *lib, Profile_config &);

	/**
	 * Symbol registered by the profile, or nullptr
	 */
	void *profile_override(char const *name);

	/**
	 * Shadow Call Stack of the program's code (loader config
	 * 'shadow_call_stack: yes')
	 *
	 * Code built with '-fsanitize=shadow-call-stack' keeps the return
	 * addresses on a stack of its own that x18 points to, as bionic sets
	 * it up per thread. The runtime gives every thread block such a stack
	 * (its base at tp-32, the current top at tp-24), enters Android code
	 * with x18 pointing to it ('scs_call'), and calls its own functions
	 * from Android code through thunks that keep x18 across them: Genode
	 * code uses x18 as a scratch register.
	 */
	void shadow_call_stack(bool);
	bool shadow_call_stack();

	enum { SCS_SIZE = 64*1024, SCS_TOP_OFFSET = -24, SCS_BASE_OFFSET = -32 };

	/**
	 * ioctl-payload function the profile registered for 'cmd', or nullptr
	 */
	Ioctl_payload_fn ioctl_payload_hook(unsigned long cmd);
}


class Android_rt::Overrides : public Android_elf::Overrides
{
	private:

		Android_elf::Memory &_code;   /* executable memory for stubs */

		/* thunks of the shadow call stack, by target */
		enum { MAX_THUNKS = 4096 };
		struct Thunk { void *target; void *code; };
		Thunk    _thunks[MAX_THUNKS] { };
		unsigned _thunk_count = 0;

		/**
		 * Code that calls 'target' with x18 kept ('art_scs_thunk'), or
		 * 'target' itself without shadow call stack
		 */
		void *_scs_thunk(void *target);

		void *_find(char const *name);

	public:

		Overrides(Android_elf::Memory &code) : _code(code) { }

		Android_elf::Memory &code_memory() { return _code; }

		void *find(char const *name) override;
		void *stub(char const *name) override;
};


/* assembly helpers (entry.S) */
extern "C" void art_tlsdesc_static();
extern "C" [[noreturn]] void art_enter(void *entry, void *raw_args);
extern "C" void art_scs_thunk();
extern "C" uint64_t art_scs_call(void const *fn, uint64_t, uint64_t,
                                         uint64_t, uint64_t);

namespace Android_rt {

	static inline uint64_t scs_arg(decltype(nullptr)) { return 0; }

	template <typename T>
	static inline uint64_t scs_arg(T v) { return (uint64_t)v; }

	/**
	 * Call the Android function 'fn' (at most four integer arguments)
	 * with x18 at the calling thread's shadow call stack
	 */
	template <typename R, typename... ARGS>
	static inline R scs_call(R (*fn)(ARGS...), auto... args)
	{
		static_assert(sizeof...(ARGS) <= 4, "scs_call: at most four arguments");
		if (!shadow_call_stack())
			return fn(args...);

		uint64_t a[4] { scs_arg(args)... };
		if constexpr (__is_same(R, void))
			art_scs_call((void const *)fn, a[0], a[1], a[2], a[3]);
		else
			return (R)art_scs_call((void const *)fn, a[0], a[1], a[2], a[3]);
	}
}

#endif /* _ANDROID_RT__RUNTIME_H_ */
