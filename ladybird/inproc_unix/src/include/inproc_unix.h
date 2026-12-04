/*
 * \brief  UNIX-domain socket pairs and shared memory within one Genode component
 * \date   2026-11-29
 *
 * SPDX-License-Identifier: MIT
 *
 * Genode's libc has neither UNIX-domain sockets nor shared-memory objects.
 * Within one component, both can be emulated: a socket pair is a pair of
 * in-memory queues that may carry file descriptors (SCM_RIGHTS), a shared-
 * memory object (shm_open, memfd_create) is memory that every mmap of it
 * returns. The descriptors of these objects are descriptors of the libc
 * (ends of pipes), so their numbers are unique and poll() can wait for them.
 *
 * It also reserves address space, see 'inproc_unix_init', and provides
 * functions of FreeBSD's libc that Genode's lacks (thread names, the futex
 * '_umtx_op' of Rust's std, which Genode's libc only stubs).
 *
 * The functions replace those of the libc in the code that is linked with
 * the options of 'inproc_unix.wrap' (-Wl,--wrap=<function>), and pass
 * descriptors of other kinds to the libc.
 */

#ifndef _INPROC_UNIX_H_
#define _INPROC_UNIX_H_

#ifdef __cplusplus
extern "C" {
#endif

/* Linux' memfd_create, which the libc lacks */
int memfd_create(char const *name, unsigned flags);

#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC       0x0001U
#define MFD_ALLOW_SEALING 0x0002U
#endif

/* functions of FreeBSD's libc that Genode's lacks */
#include <pthread.h>
#include <stddef.h>
int pthread_setname_np(pthread_t, char const *);
int pthread_getname_np(pthread_t, char *, size_t);
int pthread_getthreadid_np(void);
int pthread_mutexattr_setpshared(pthread_mutexattr_t *, int);

/*
 * Process IDs of emulated processes: getpid() returns the ID set for the
 * calling thread, or 1, the ID of the component
 */
#include <sys/types.h>
void inproc_unix_set_thread_pid(pid_t);

/*
 * Keep 'fd' open on the next close(): a parent that spawns a child process
 * (a thread) passes the descriptor and closes its own copy, which is the
 * child's copy as well
 */
void inproc_unix_hold_fd(int fd);

/*
 * A function each new thread calls first (threads made by pthread_create of
 * the code linked with 'inproc_unix.wrap'), for diagnostics
 */
void inproc_unix_set_thread_start_hook(void (*)(void));

/* whether 'fd' is a socket or shared-memory object of this library */
int inproc_unix_is_emulated(int fd);

#ifdef __cplusplus
}

namespace Genode { struct Env; }

/*
 * Enable reservations of address space: an anonymous mmap with PROT_NONE
 * reserves, mprotect or mmap with MAP_FIXED commit memory in a reservation,
 * mmap with MAP_FIXED and PROT_NONE gives it back. Without this call, such
 * an mmap fails.
 */
void inproc_unix_init(Genode::Env &);
#endif

#endif /* _INPROC_UNIX_H_ */
