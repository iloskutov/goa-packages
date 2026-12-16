/*
 * \brief  Runtime client of Android_fifo sessions
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <android_rt/fifo.h>
#include <android_rt/trace.h>

using namespace Android_rt;

enum { EIO_ = 5, ENOENT_ = 2 };


Fifo_file::~Fifo_file()
{
	if (_managed) io_dissolve(_signal);
}


int Fifo_file::open(char const *label, int linux_flags)
{
	using Result = Connection::Result;

	switch (linux_flags & 3) {
	case 0:  _end = Session::READER; break;
	case 1:  _end = Session::WRITER; break;
	default: _end = Session::READER | Session::WRITER; break;
	}

	Genode::String<16> const args("end=", _end);
	Result const r = _conn.open(label, args.string());
	if (r == Result::DENIED) return ENOENT_;
	if (r != Result::OK) {
		Genode::error("android_rt: fifo '", Genode::Cstring(label),
		              "': Android_fifo session request failed");
		return EIO_;
	}

	try {
		_ds.construct(Android_rt::env().rm(), _conn.client().dataspace());
		_ring.construct(_ds->local_addr<void>(), _ds->size());
		Genode::Signal_context_capability const sigh = io_manage(_signal);
		_managed = true;
		_conn.client().sigh(sigh);
	} catch (...) {
		Genode::error("android_rt: fifo '", Genode::Cstring(label),
		              "': dataspace attach or signal registration failed");
		return EIO_;
	}
	if (!_ring->valid()) {
		Genode::error("android_rt: fifo '", Genode::Cstring(label), "': invalid ring");
		return EIO_;
	}
	return 0;
}


size_t Fifo_file::read(void *buf, size_t n)
{
	if (!reads()) return 0;
	size_t const k = _ring->read(buf, n);
	if (k && _ring->wake_writer()) {
		Rt_trace::instant("fifo_wake, writer");
		_conn.client().wake();
	}
	return k;
}


size_t Fifo_file::write(void const *buf, size_t n)
{
	if (!writes()) return 0;
	size_t const k = _ring->write(buf, n);
	if (k && _ring->wake_reader()) {
		Rt_trace::instant("fifo_wake, reader");
		_conn.client().wake();
	}
	return k;
}


unsigned Fifo_file::ready()
{
	/* mark each side that is not ready, then check again (ring.h) */
	if (reads() && !readable()) reader_waits();
	if (writes() && !writable()) writer_waits();
	return (readable() ? 1u : 0u) | (writable() ? 2u : 0u) | (eof() ? 4u : 0u);
}
