/*
 * \brief  Functions of FreeBSD's libc that Genode's lacks or only stubs
 * \date   2026-11-29
 *
 * SPDX-License-Identifier: MIT
 *
 * Thread names, FreeBSD's futex '_umtx_op' (which Rust's std uses for its
 * locks), sched_yield, and the unwinder's walk of the stack (Rust's
 * backtraces).
 */

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <inproc_unix.h>

namespace {

thread_local char thread_name[16];
thread_local pid_t thread_pid;

/* FreeBSD's <sys/umtx.h> */
enum {
	UMTX_OP_WAKE              = 3,
	UMTX_OP_WAIT_UINT         = 11,
	UMTX_OP_WAIT_UINT_PRIVATE = 15,
	UMTX_OP_WAKE_PRIVATE      = 16,
	UMTX_ABSTIME              = 1,
};

struct Umtx_time { struct timespec timeout; uint32_t flags; uint32_t clockid; };

enum { BUCKETS = 64 };

struct Bucket
{
	pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
	pthread_cond_t  cond  = PTHREAD_COND_INITIALIZER;
};

Bucket buckets[BUCKETS];

Bucket &bucket(void const *addr) { return buckets[((uintptr_t)addr >> 2) % BUCKETS]; }


long long ns_of(struct timespec const &t) { return t.tv_sec * 1000000000LL + t.tv_nsec; }


/* deadline on CLOCK_REALTIME, the clock of pthread_cond_timedwait */
struct timespec realtime_deadline(Umtx_time const *t, size_t size)
{
	long long remaining;
	if (size >= sizeof(Umtx_time) && (t->flags & UMTX_ABSTIME)) {
		struct timespec now;
		clock_gettime(t->clockid, &now);
		remaining = ns_of(t->timeout) - ns_of(now);
	} else {
		remaining = ns_of(t->timeout);
	}
	if (remaining < 0) remaining = 0;

	struct timespec rt;
	clock_gettime(CLOCK_REALTIME, &rt);
	long long const deadline = ns_of(rt) + remaining;
	return { (time_t)(deadline / 1000000000LL), (long)(deadline % 1000000000LL) };
}

} /* anonymous namespace */


extern "C" {

int pthread_setname_np(pthread_t thread, char const *name)
{
	if (thread == pthread_self() && name) {
		strncpy(thread_name, name, sizeof(thread_name) - 1);
		thread_name[sizeof(thread_name) - 1] = 0;
	}
	return 0;
}


int pthread_getname_np(pthread_t thread, char *name, size_t len)
{
	if (!len) return ERANGE;
	name[0] = 0;
	if (thread == pthread_self()) {
		strncpy(name, thread_name, len - 1);
		name[len - 1] = 0;
	}
	return 0;
}


/* threads: a hook at the start of each, for diagnostics of the component */
static void (*thread_start_hook)();

struct Thread_start { void *(*start)(void *); void *arg; pid_t pid; };

static void *thread_trampoline(void *argument)
{
	Thread_start ts = *(Thread_start *)argument;
	delete (Thread_start *)argument;
	thread_pid = ts.pid;   /* a thread belongs to the emulated process of its creator */
	if (thread_start_hook) thread_start_hook();
	return ts.start(ts.arg);
}

int __real_pthread_create(pthread_t *, pthread_attr_t const *, void *(*)(void *), void *);

int __wrap_pthread_create(pthread_t *thread, pthread_attr_t const *attr,
                          void *(*start)(void *), void *arg)
{
	Thread_start *ts = new Thread_start { start, arg, thread_pid };
	int result = __real_pthread_create(thread, attr, thread_trampoline, ts);
	if (result) delete ts;
	return result;
}

void inproc_unix_set_thread_start_hook(void (*hook)())
{
	thread_start_hook = hook;
}


/* the process ID of the thread's emulated process, or 1, the component */
void inproc_unix_set_thread_pid(pid_t pid)
{
	thread_pid = pid;
}


pid_t __wrap_getpid(void)
{
	return thread_pid ? thread_pid : 1;
}


/* all threads are of one component, so a lock is shared without the attribute */
int pthread_mutexattr_setpshared(pthread_mutexattr_t *, int)
{
	return 0;
}


int pthread_getthreadid_np(void)
{
	return (int)(uintptr_t)pthread_self();
}


int __wrap__umtx_op(void *obj, int op, unsigned long val, void *uaddr, void *uaddr2)
{
	switch (op) {
	case UMTX_OP_WAIT_UINT:
	case UMTX_OP_WAIT_UINT_PRIVATE:
	{
		Bucket &b = bucket(obj);
		pthread_mutex_lock(&b.mutex);
		if (__atomic_load_n((uint32_t *)obj, __ATOMIC_SEQ_CST) != (uint32_t)val) {
			pthread_mutex_unlock(&b.mutex);
			return 0;
		}
		int result = 0;
		if (uaddr2) {
			struct timespec const deadline =
				realtime_deadline((Umtx_time const *)uaddr2, (size_t)(uintptr_t)uaddr);
			if (pthread_cond_timedwait(&b.cond, &b.mutex, &deadline) == ETIMEDOUT) {
				errno  = ETIMEDOUT;
				result = -1;
			}
		} else {
			pthread_cond_wait(&b.cond, &b.mutex);
		}
		pthread_mutex_unlock(&b.mutex);
		return result;
	}
	case UMTX_OP_WAKE:
	case UMTX_OP_WAKE_PRIVATE:
	{
		/* all waiters of the bucket wake and check their words again */
		Bucket &b = bucket(obj);
		pthread_mutex_lock(&b.mutex);
		pthread_cond_broadcast(&b.cond);
		pthread_mutex_unlock(&b.mutex);
		return 0;
	}
	default:
		errno = ENOSYS;
		return -1;
	}
}


/*
 * Genode's libc lacks sched_yield (a stub that warns and returns). Code that
 * waits by spinning, e.g. AK::Singleton while another thread constructs the
 * instance, or Rust's spin loops, then never lets the thread it waits for run
 * on its CPU. A short sleep blocks the thread for real instead.
 */
int __wrap_sched_yield(void)
{
	usleep(100);
	return 0;
}


/* backtraces of Rust's panics: the unwinder of ld.lib.so lacks the walk */
struct _Unwind_Context;
typedef int (*_Unwind_Trace_Fn)(struct _Unwind_Context *, void *);

int _Unwind_Backtrace(_Unwind_Trace_Fn, void *)
{
	return 5; /* _URC_END_OF_STACK */
}

uintptr_t _Unwind_GetIP(struct _Unwind_Context *)
{
	return 0;
}

} /* extern "C" */
