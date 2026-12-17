/*
 * \brief  Runtime client of Android_fifo sessions (one per open fifo)
 *
 * A fifo of the loader config with a label ('+ fifo | path: ... | label:
 * <name>') is a ring in memory shared with the other process
 * (android_fifo/ring.h), not a VFS file. Reads and writes copy from and
 * into the ring; the broker is called only to open, to close and to wake
 * the other side when that side waits. Its signals arrive at the io
 * thread, like a chardev's.
 *
 * Not thread-safe: dev.cc calls it under its mutex.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _ANDROID_RT__FIFO_H_
#define _ANDROID_RT__FIFO_H_

#include <android_fifo/ring.h>
#include <android_fifo_session/android_fifo_session.h>
#include <android_rt/io.h>
#include <base/attached_dataspace.h>
#include <try_connection.h>

namespace Android_rt { class Fifo_file; }


class Android_rt::Fifo_file : Genode::Noncopyable
{
	public:

		using Session = Android_fifo_session::Session;

	private:

		using Connection = Genode_pixel::Try_connection<Session, Android_fifo_session::Session_client>;

		Connection                                        _conn { Android_rt::env() };
		Genode::Constructible<Genode::Attached_dataspace> _ds { };
		Genode::Constructible<Android_fifo::Ring>         _ring { };
		Io_signal                                         _signal { };
		bool                                              _managed = false;
		unsigned                                          _end = 0;

	public:

		bool reads()  const { return _end & Session::READER; }
		bool writes() const { return _end & Session::WRITER; }

		Fifo_file() { }
		~Fifo_file();

		/**
		 * \param label  the fifo's name at the broker
		 * \return 0 or a Linux errno
		 */
		int open(char const *label, int linux_flags);

		/**
		 * \return bytes copied, 0 if the caller has to wait (or at the end)
		 */
		size_t read(void *buf, size_t n);
		size_t write(void const *buf, size_t n);

		bool eof() const { return reads() && _ring->eof(); }

		/**
		 * The other side will be woken by a change: call after 'read'/'write'
		 * returned 0, then check again before waiting
		 */
		void reader_waits() { _ring->reader_waits(); }
		void writer_waits() { _ring->writer_waits(); }

		bool readable() const { return reads() && _ring->readable(); }
		bool writable() const { return writes() && _ring->writable(); }

		/* space for 'n' bytes of a write, all of them up to PIPE_BUF */
		bool room_for(size_t n) const { return _ring->room_for(n); }

		/**
		 * Key of the readiness changes of this file (see io.h)
		 */
		void const *io_key() const { return &_signal; }

		/**
		 * poll() readiness as of dev_ready(): bit 0 readable, bit 1
		 * writeable, bit 2 hang-up; marks the waiting sides, as the
		 * caller waits if nothing is ready
		 */
		unsigned ready();
};

#endif /* _ANDROID_RT__FIFO_H_ */
