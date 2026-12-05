/*
 * Copyright (c) 2026, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// The Genode side of the component, apart from Ladybird's code, whose AK clashes with Genode's names.

#include <inproc_unix.h>
#include <libc/args.h>
#include <libc/component.h>

#include <base/log.h>
#include <base/sleep.h>
#include <base/thread.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

extern char** environ;

namespace {

/*
 * A report of crashes for Genode on Linux only (base-linux): a handler of
 * SIGSEGV/SIGBUS/SIGILL installed by raw Linux system calls, which prints the
 * faulting address, the registers that locate the code, and the return
 * addresses along the frame pointers, then leaves the signal to Genode's own
 * handler. It runs on the alternate signal stack that Genode sets up for each
 * thread. Enabled by the environment variable LADYBIRD_LINUX_CRASH_HANDLER,
 * which must not be set on other kernels.
 */

long linux_syscall(long number, long a0, long a1, long a2, long a3)
{
    register long x8 asm("x8") = number;
    register long x0 asm("x0") = a0;
    register long x1 asm("x1") = a1;
    register long x2 asm("x2") = a2;
    register long x3 asm("x3") = a3;
    asm volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory");
    return x0;
}

enum : long { LX_RT_SIGACTION = 134, LX_SIGILL = 4, LX_SIGBUS = 7, LX_SIGSEGV = 11 };
enum : unsigned long { LX_SA_SIGINFO = 4, LX_SA_ONSTACK = 0x08000000, LX_SA_RESETHAND = 0x80000000 };

struct Lx_sigaction {
    void (*handler)(int, void*, void*);
    unsigned long flags;
    void (*restorer)();
    unsigned long mask;
};

bool plausible_frame(unsigned long fp) { return fp > 0x1000 && (fp & 0xf) == 0; }

void crash_handler(int signum, void* info, void* context)
{
    using Genode::Hex;
    auto* ctx = static_cast<unsigned char*>(context);
    auto fault_address = *reinterpret_cast<unsigned long*>(static_cast<unsigned char*>(info) + 16);
    auto* regs = reinterpret_cast<unsigned long*>(ctx + 184);
    auto sp = *reinterpret_cast<unsigned long*>(ctx + 432);
    auto pc = *reinterpret_cast<unsigned long*>(ctx + 440);

    Genode::raw("ladybird: signal ", signum, " at address ", Hex(fault_address),
                ", pc ", Hex(pc), ", lr ", Hex(regs[30]), ", sp ", Hex(sp), ", fp ", Hex(regs[29]));
    {
        Genode::Thread::Stack_info const stack = Genode::Thread::mystack();
        char name[16] {};
        pthread_getname_np(pthread_self(), name, sizeof(name));
        Genode::raw("ladybird: thread '", Genode::Cstring(name), "' stack ", Hex(stack.base), "..", Hex(stack.top));
    }

    unsigned long fp = regs[29];
    for (int i = 0; i < 100 && plausible_frame(fp); i++) {
        auto* frame = reinterpret_cast<unsigned long*>(fp);
        Genode::raw("ladybird:   frame ", i, ": ", Hex(frame[1]));
        if (frame[0] <= fp)
            break;
        fp = frame[0];
    }
    /* the handler was installed with SA_RESETHAND, the fault recurs with Genode's or the default action */
}

/*
 * Backtraces of all threads, for hangs: a thread signals every Linux thread
 * of the component, whose handler prints its frame pointers.
 */
enum : long { LX_GETPID = 172, LX_TGKILL = 131, LX_NANOSLEEP = 101 };

volatile int dump_lock;

void dump_handler(int, void*, void* context)
{
    while (__atomic_exchange_n(&dump_lock, 1, __ATOMIC_ACQUIRE))
        ;
    auto* ctx = static_cast<unsigned char*>(context);
    auto* regs = reinterpret_cast<unsigned long*>(ctx + 184);
    auto pc = *reinterpret_cast<unsigned long*>(ctx + 440);
    using Genode::Hex;
    Genode::raw("ladybird: thread dump: pc ", Hex(pc), ", lr ", Hex(regs[30]));
    unsigned long fp = regs[29];
    for (int i = 0; i < 40 && plausible_frame(fp); i++) {
        auto* frame = reinterpret_cast<unsigned long*>(fp);
        Genode::raw("ladybird:   frame ", i, ": ", Hex(frame[1]));
        if (frame[0] <= fp)
            break;
        fp = frame[0];
    }
    __atomic_store_n(&dump_lock, 0, __ATOMIC_RELEASE);
}

enum { MAX_THREADS = 512, LX_GETTID = 178, LX_SIGCANCEL = 32 };
long thread_ids[MAX_THREADS];
int  num_thread_ids;

void record_thread()
{
    int index = __atomic_fetch_add(&num_thread_ids, 1, __ATOMIC_RELAXED);
    if (index < MAX_THREADS)
        thread_ids[index] = linux_syscall(LX_GETTID, 0, 0, 0, 0);
}

void dump_all_threads()
{
    long pid = linux_syscall(LX_GETPID, 0, 0, 0, 0);

    /* Genode's handler of its cancel signal is replaced while the threads report */
    Lx_sigaction dump_action { dump_handler, LX_SA_SIGINFO | LX_SA_ONSTACK, nullptr, 0 };
    Lx_sigaction genode_action { };
    linux_syscall(LX_RT_SIGACTION, LX_SIGCANCEL, (long)&dump_action, (long)&genode_action, 8);

    int const count = num_thread_ids < MAX_THREADS ? num_thread_ids : MAX_THREADS;
    for (int i = 0; i < count; i++) {
        Genode::raw("ladybird: thread ", i, " (tid ", thread_ids[i], ")");
        linux_syscall(LX_TGKILL, pid, thread_ids[i], LX_SIGCANCEL, 0);
        struct { long sec, nsec; } delay { 0, 200 * 1000 * 1000 };
        linux_syscall(LX_NANOSLEEP, (long)&delay, 0, 0, 0);
    }
    linux_syscall(LX_RT_SIGACTION, LX_SIGCANCEL, (long)&genode_action, 0, 8);
}

void* dump_watchdog(void* argument)
{
    long seconds = reinterpret_cast<long>(argument);
    struct { long sec, nsec; } delay { seconds, 0 };
    linux_syscall(LX_NANOSLEEP, (long)&delay, 0, 0, 0);
    // a few samples, five seconds apart
    for (int i = 0; i < 6; i++) {
        Genode::raw("ladybird: dumping the threads after ", seconds + 5 * i, " seconds");
        dump_all_threads();
        struct { long sec, nsec; } pause { 5, 0 };
        linux_syscall(LX_NANOSLEEP, (long)&pause, 0, 0, 0);
    }
    return nullptr;
}

void install_linux_crash_handler()
{
    record_thread();
    inproc_unix_set_thread_start_hook(record_thread);

    if (char const* after = getenv("LADYBIRD_LINUX_THREAD_DUMP_AFTER")) {
        pthread_t thread;
        pthread_create(&thread, nullptr, dump_watchdog, reinterpret_cast<void*>(atol(after)));
    }

    Lx_sigaction action { crash_handler, LX_SA_SIGINFO | LX_SA_ONSTACK | LX_SA_RESETHAND, nullptr, 0 };
    long const signals[] = { LX_SIGSEGV, LX_SIGBUS, LX_SIGILL };
    for (long signum : signals)
        linux_syscall(LX_RT_SIGACTION, signum, (long)&action, 0, 8);
}

}

#include "BrowserWindow.h"
#include "Bridge.h"

static Genode::Env* component_env;

// For what the browser opens besides its window, e.g. the Play sessions of the audio output
Genode::Env& ladybird_genode_env();
Genode::Env& ladybird_genode_env() { return *component_env; }

[[noreturn]] void ladybird_genode_exit(int code);

// The other services still run when the Hub ends, so not the libc's exit(), whose atexit handlers destroy the statics
// of all of them under their feet, but the parent's.
[[noreturn]] void ladybird_genode_exit(int code)
{
    component_env->parent().exit(code);
    Genode::sleep_forever();
}

void Libc::Component::construct(Libc::Env& env)
{
    component_env = &env;
    inproc_unix_init(env);

    Libc::with_libc([&] {
        int argc = 0;
        char** argv = nullptr;
        char** envp = nullptr;
        populate_args_and_env(env, argc, argv, envp);
        environ = envp;

        /* the name in Ladybird's log and its Process::get_name() */
        setprogname(argc > 0 ? argv[0] : "ladybird");

        if (getenv("LADYBIRD_LINUX_CRASH_HANDLER"))
            install_linux_crash_handler();

        /* only the text of the page, no window */
        for (int i = 1; i < argc; i++) {
            if (!strcmp(argv[i], "--headless=text")) {
                LadybirdGenode::start_browser(argc, argv);
                return;
            }
        }

        /* the window and LVGL live on a thread of their own, the browser on threads of its own */
        ladybird_genode_create_window(env, argc, argv);
    });
}
