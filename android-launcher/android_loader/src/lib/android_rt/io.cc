/*
 * \brief  Runtime-wide io condition, io thread, Genode environment
 * \author Ivan Loskutov
 * \date   2026-09-26
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <android_rt/runtime.h>
#include <android_rt/io.h>
#include <android_rt/trace.h>
#include <util/reconstructible.h>

#include <pthread.h>
#include <time.h>
#include <unistd.h>

using namespace Android_rt;

namespace {

	Genode::Env       *genode_env;
	pthread_mutex_t    io_mutex;
	pthread_condattr_t io_condattr;   /* CLOCK_MONOTONIC */
	unsigned           generation;

	/* io waiters, each on the stack of its thread, with its own condition */
	struct Io_waiter
	{
		Android_rt::Io_keys const *keys;      /* nullptr: any change */
		pthread_cond_t             cond;
		bool                       woken;
		Io_waiter                 *next;
	};

	Io_waiter *io_waiters;

	/* futex: the waiters, each on the stack of its thread */
	struct Futex_waiter
	{
		uint32_t const *addr;
		uint32_t        bitset;
		bool            woken;
		Futex_waiter   *next;
	};

	pthread_mutex_t futex_mutex;
	pthread_cond_t  futex_cond;
	Futex_waiter   *futex_waiters;

	Genode::Constructible<Genode::Signal_receiver> receiver;

	void *io_thread(void *)
	{
		for (;;) {
			Genode::Signal s = receiver->wait_for_signal();
			Rt_trace::instant("io_signal, ctx: ", Genode::Hex(Genode::addr_t(s.context())),
			                  ", num: ", s.num());
			Io_signal *ctx = static_cast<Io_signal *>(s.context());
			if (ctx) __atomic_store_n(&ctx->stale, 1u, __ATOMIC_RELEASE);
			io_notify(ctx);
		}
		return nullptr;
	}
}


void Android_rt::init_genode(Genode::Env &e)
{
	genode_env = &e;

	pthread_mutex_init(&io_mutex, nullptr);
	pthread_condattr_init(&io_condattr);
	pthread_condattr_setclock(&io_condattr, CLOCK_MONOTONIC);
	pthread_mutex_init(&futex_mutex, nullptr);
	pthread_cond_init(&futex_cond, &io_condattr);

	receiver.construct();
	pthread_t t;
	if (pthread_create(&t, nullptr, io_thread, nullptr) == 0) {
		pthread_detach(t);
	} else {
		/*
		 * Without the io thread, chardev readiness signals never arrive and
		 * every future 'io_wait()' on them would block forever: fatal, not a
		 * degraded mode.
		 */
		Genode::error("android_rt: cannot start the io thread");
		::_exit(1);
	}
}


Genode::Env &Android_rt::env() { return *genode_env; }

unsigned Android_rt::io_generation() { return __atomic_load_n(&generation, __ATOMIC_ACQUIRE); }


static void notify(void const *key)
{
	unsigned woken = 0;
	pthread_mutex_lock(&io_mutex);
	unsigned const gen = __atomic_add_fetch(&generation, 1u, __ATOMIC_ACQ_REL);
	for (Io_waiter *w = io_waiters; w; w = w->next)
		if (!w->woken && (!key || !w->keys || w->keys->any || w->keys->has(key))) {
			w->woken = true;
			pthread_cond_signal(&w->cond);
			woken++;
		}
	pthread_mutex_unlock(&io_mutex);
	Rt_trace::instant("io_notify, gen: ", gen, ", key: ", Genode::Hex(Genode::addr_t(key)),
	                  ", woken: ", woken);
}


void Android_rt::io_notify()                 { notify(nullptr); }
void Android_rt::io_notify(void const *key)  { notify(key); }


long Android_rt::io_now_ms()
{
	timespec ts { };
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return long(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}


static bool wait(unsigned seen, int timeout_ms, Android_rt::Io_keys const *keys)
{
	timespec deadline { };
	if (timeout_ms > 0) {
		clock_gettime(CLOCK_MONOTONIC, &deadline);
		deadline.tv_sec  += timeout_ms / 1000;
		deadline.tv_nsec += long(timeout_ms % 1000) * 1000000;
		if (deadline.tv_nsec >= 1000000000) { deadline.tv_sec++; deadline.tv_nsec -= 1000000000; }
	}

	Rt_trace::begin("io_wait, seen: ", seen, ", timeout_ms: ", timeout_ms,
	                ", keys: ", keys ? keys->count : 0);
	pthread_mutex_lock(&io_mutex);

	/* a change since the snapshot, of whatever key: the caller re-checks */
	bool changed = io_generation() != seen;

	if (!changed && timeout_ms != 0) {
		Io_waiter w { keys, { }, false, io_waiters };
		pthread_cond_init(&w.cond, &io_condattr);
		io_waiters = &w;

		int r = 0;
		while (!w.woken && r == 0)
			r = timeout_ms < 0 ? pthread_cond_wait(&w.cond, &io_mutex)
			                   : pthread_cond_timedwait(&w.cond, &io_mutex, &deadline);
		changed = w.woken;

		for (Io_waiter **p = &io_waiters; *p; p = &(*p)->next)
			if (*p == &w) { *p = w.next; break; }
		pthread_cond_destroy(&w.cond);
	}
	pthread_mutex_unlock(&io_mutex);
	Rt_trace::end("io_wait, woken: ", changed ? 1 : 0, ", gen: ", io_generation());
	return changed;
}


bool Android_rt::io_wait(unsigned seen, int timeout_ms) { return wait(seen, timeout_ms, nullptr); }

bool Android_rt::io_wait(unsigned seen, int timeout_ms, Io_keys const &keys) {
	return wait(seen, timeout_ms, &keys); }


/*
 * Linux futex within this process (FUTEX_WAIT/WAKE, their _BITSET forms):
 * EventFlag of libfmq waits on a word in shared memory, which only threads
 * of this process wake. A wait on a word that another component changes
 * ends by its timeout.
 */
long Android_rt::futex(uint32_t *addr, int op, uint32_t val, timespec const *ts, uint32_t val3)
{
	enum { WAIT = 0, WAKE = 1, WAIT_BITSET = 9, WAKE_BITSET = 10,
	       CLOCK_REALTIME_FLAG = 256, CMD_MASK = 127,
	       E_AGAIN = 11, E_INVAL = 22, E_TIMEDOUT = 110, E_NOSYS = 38 };

	int const cmd = op & CMD_MASK;

	if (cmd == WAKE || cmd == WAKE_BITSET) {
		uint32_t const bitset = cmd == WAKE ? ~0u : val3;
		if (!bitset) { set_errno(E_INVAL); return -1; }
		long n = 0;
		pthread_mutex_lock(&futex_mutex);
		for (Futex_waiter *w = futex_waiters; w && n < long(val); w = w->next)
			if (w->addr == addr && !w->woken && (w->bitset & bitset)) { w->woken = true; n++; }
		if (n) pthread_cond_broadcast(&futex_cond);
		pthread_mutex_unlock(&futex_mutex);
		Rt_trace::instant("futex_wake, addr: ", Genode::Hex(Genode::addr_t(addr)), ", max: ", val,
		                  ", woken: ", n);
		return n;
	}

	if (cmd != WAIT && cmd != WAIT_BITSET) {
		Genode::warning("android_rt: futex op ", op, " not supported");
		set_errno(E_NOSYS);
		return -1;
	}

	uint32_t const bitset = cmd == WAIT ? ~0u : val3;
	if (!bitset) { set_errno(E_INVAL); return -1; }

	/* the deadline on CLOCK_MONOTONIC: WAIT relative, WAIT_BITSET absolute */
	timespec deadline { };
	if (ts) {
		if (cmd == WAIT) {
			clock_gettime(CLOCK_MONOTONIC, &deadline);
			deadline.tv_sec  += ts->tv_sec;
			deadline.tv_nsec += ts->tv_nsec;
		} else if (op & CLOCK_REALTIME_FLAG) {
			timespec mono { }, real { };
			clock_gettime(CLOCK_MONOTONIC, &mono);
			clock_gettime(CLOCK_REALTIME,  &real);
			deadline.tv_sec  = mono.tv_sec  + (ts->tv_sec  - real.tv_sec);
			deadline.tv_nsec = mono.tv_nsec + (ts->tv_nsec - real.tv_nsec);
		} else {
			deadline = *ts;
		}
		while (deadline.tv_nsec >= 1000000000) { deadline.tv_sec++; deadline.tv_nsec -= 1000000000; }
		while (deadline.tv_nsec < 0)           { deadline.tv_sec--; deadline.tv_nsec += 1000000000; }
	}

	pthread_mutex_lock(&futex_mutex);

	if (__atomic_load_n(addr, __ATOMIC_SEQ_CST) != val) {
		pthread_mutex_unlock(&futex_mutex);
		Rt_trace::instant("futex_again, addr: ", Genode::Hex(Genode::addr_t(addr)));
		set_errno(E_AGAIN);
		return -1;
	}

	Futex_waiter w { addr, bitset, false, futex_waiters };
	futex_waiters = &w;

	Rt_trace::begin("futex_wait, addr: ", Genode::Hex(Genode::addr_t(addr)), ", val: ", val,
	                ", timed: ", ts ? 1 : 0);
	int r = 0;
	while (!w.woken && r == 0)
		r = ts ? pthread_cond_timedwait(&futex_cond, &futex_mutex, &deadline)
		       : pthread_cond_wait(&futex_cond, &futex_mutex);

	for (Futex_waiter **p = &futex_waiters; *p; p = &(*p)->next)
		if (*p == &w) { *p = w.next; break; }

	pthread_mutex_unlock(&futex_mutex);
	Rt_trace::end("futex_wait, woken: ", w.woken ? 1 : 0);

	if (w.woken) return 0;
	set_errno(E_TIMEDOUT);
	return -1;
}


Genode::Signal_context_capability Android_rt::io_manage(Io_signal &s) { return receiver->manage(s); }

void Android_rt::io_dissolve(Io_signal &s) { receiver->dissolve(s); }
