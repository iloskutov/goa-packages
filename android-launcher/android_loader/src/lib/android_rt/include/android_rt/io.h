/*
 * \brief  Runtime-wide io condition and readiness signals
 * \author Ivan Loskutov
 * \date   2026-09-26
 *
 * Every readiness change of a runtime descriptor (pipe, eventfd, chardev
 * session signal) bumps one generation counter. A change of one object (its
 * key: a pipe, a descriptor, an Io_signal) wakes the waiters on that key
 * and those that wait for any change; a change without a key (a close)
 * wakes all. Waiters snapshot the generation BEFORE checking readiness and
 * return at once if it changed meanwhile, so a change in between is never
 * lost. Chardev readiness signals arrive at the io thread through a
 * Signal_receiver (contexts can be managed from any thread), keyed by their
 * Io_signal.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _ANDROID_RT__IO_H_
#define _ANDROID_RT__IO_H_

#include <base/env.h>
#include <base/signal.h>

#include <stdint.h>
#include <time.h>

namespace Android_rt {

	/**
	 * Genode environment (valid after init_genode)
	 */
	Genode::Env &env();

	unsigned io_generation();

	/**
	 * Readiness may have changed: wake all waiters
	 */
	void io_notify();

	/**
	 * Readiness of the object 'key' may have changed: wake its waiters and
	 * the waiters for any change
	 */
	void io_notify(void const *key);

	/**
	 * The objects a waiter waits on, beyond the changes without a key
	 */
	struct Io_keys
	{
		enum { MAX = 64 };

		void const *key[MAX] { };
		unsigned    count = 0;
		bool        any   = false;   /* too many keys: wait for any change */

		void add(void const *k)
		{
			if (!k || has(k)) return;
			if (count == MAX) any = true;
			else              key[count++] = k;
		}

		bool has(void const *k) const
		{
			for (unsigned i = 0; i < count; i++) if (key[i] == k) return true;
			return false;
		}
	};

	/**
	 * Wait until the generation differs from 'seen'
	 *
	 * \param timeout_ms  -1 forever, 0 no wait
	 * \return true if the generation changed
	 */
	bool io_wait(unsigned seen, int timeout_ms);

	/**
	 * Wait for a change of one of 'keys', or one without a key, after the
	 * generation 'seen'
	 *
	 * \param timeout_ms  -1 forever, 0 no wait
	 * \return true if such a change (or any change before the wait began)
	 *         happened
	 */
	bool io_wait(unsigned seen, int timeout_ms, Io_keys const &keys);

	/**
	 * Monotonic milliseconds
	 */
	long io_now_ms();

	/**
	 * Linux futex(2) within this process: FUTEX_WAIT, FUTEX_WAKE and their
	 * _BITSET forms, -1 with errno set on failure
	 */
	long futex(uint32_t *addr, int op, uint32_t val, ::timespec const *ts, uint32_t val3);

	/**
	 * Readiness signal of one chardev session
	 */
	struct Io_signal : Genode::Signal_context
	{
		unsigned stale = 1;   /* set by the io thread, cleared by the reader */
	};

	Genode::Signal_context_capability io_manage(Io_signal &);
	void io_dissolve(Io_signal &);

	/**
	 * \return true if 'stale' was set (and clear it)
	 */
	inline bool io_take_stale(Io_signal &s)
	{
		return __atomic_exchange_n(&s.stale, 0u, __ATOMIC_ACQ_REL) != 0;
	}
}

#endif /* _ANDROID_RT__IO_H_ */
