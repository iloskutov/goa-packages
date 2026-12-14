/*
 * \brief  One end of a fifo of the Android_fifo broker, on the entrypoint
 *
 * The session stays open as long as the object: a reader of a fifo whose
 * last writer left sees the end of it (POLLHUP), which a select() of gpsd
 * would report at once, again and again.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _FIFO_END_H_
#define _FIFO_END_H_

#include <android_fifo/ring.h>
#include <android_fifo_session/android_fifo_session.h>
#include <base/attached_dataspace.h>
#include <base/connection.h>

namespace Gnss_nmea { struct Fifo_end; }


struct Gnss_nmea::Fifo_end : Genode::Noncopyable
{
	using Session = Android_fifo_session::Session;

	struct Connection : Genode::Connection<Session>, Android_fifo_session::Session_client
	{
		Connection(Genode::Env &env, Genode::Session_label const &label, unsigned end)
		:
			Genode::Connection<Session>(env, label, Genode::Ram_quota { Session::RAM_QUOTA },
			                            Args("end=", end)),
			Session_client(cap())
		{ }
	};

	Connection                 _conn;
	Genode::Attached_dataspace _ds;
	Android_fifo::Ring         _ring { _ds.local_addr<void>(), _ds.size() };

	Fifo_end(Genode::Env &env, Genode::Session_label const &name, unsigned end,
	         Genode::Signal_context_capability sigh)
	:
		_conn(env, name, end), _ds(env.rm(), _conn.dataspace())
	{
		_conn.sigh(sigh);
	}

	bool valid() const { return _ring.valid(); }

	/**
	 * \return false if the fifo has no room for all of 'n'
	 */
	bool write(void const *buf, Genode::size_t n)
	{
		if (_ring.write(buf, n) != n) return false;
		if (_ring.wake_reader()) _conn.wake();
		return true;
	}

	/**
	 * Call 'fn(char const *, size_t)' for all data in the fifo, then mark
	 * the reader as waiting (the next write signals it)
	 */
	void drain(auto const &fn)
	{
		char buf[512];
		for (;;) {
			Genode::size_t const n = _ring.read(buf, sizeof(buf));
			if (n) {
				if (_ring.wake_writer()) _conn.wake();
				fn(buf, n);
				continue;
			}
			_ring.reader_waits();
			if (_ring.used() == 0) return;
		}
	}
};

#endif /* _FIFO_END_H_ */
