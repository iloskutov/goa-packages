/*
 * \brief  Trace events of the runtime, for Perfetto
 * \date   2026-12-15
 *
 * Checkpoints with debug info: "name, key: value, ..." becomes the event
 * 'name' with an argument per pair in the FXT trace (muesli's fxt policy
 * and fxt_trace), decimal and 0x values as numbers. 'begin' and 'end' on
 * the same thread make a duration, 'instant' an instant event. They show
 * where the emulation waits: io_wait, futex, condition variables,
 * semaphores, sleeps, poll/select/epoll_wait, chardev readiness.
 *
 * The text is formatted even without a tracing session (the thread's
 * logger then drops the event), so these are placed at waits and
 * readiness changes only, never in loops that do not block.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _ANDROID_RT__TRACE_H_
#define _ANDROID_RT__TRACE_H_

#include <base/trace/events.h>
#include <util/string.h>

namespace Android_rt::Rt_trace {

	using Type = Genode::Trace::Checkpoint::Type;

	static inline void point(Type type, auto &&... args)
	{
		Genode::String<160> const text(args...);
		Genode::Trace::Checkpoint(text.string(), 0, nullptr, type);
	}

	static inline void instant(auto &&... args) { point(Type::UNDEF, args...); }
	static inline void begin  (auto &&... args) { point(Type::START, args...); }
	static inline void end    (auto &&... args) { point(Type::END,   args...); }
}

#endif /* _ANDROID_RT__TRACE_H_ */
