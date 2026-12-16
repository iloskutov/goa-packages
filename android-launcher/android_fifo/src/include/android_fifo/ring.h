/*
 * \brief  Byte ring of a fifo in memory shared by its reader and writer
 *
 * The ring is the data path of a fifo between two components: the writer
 * copies into it, the reader out of it, without a call to anyone. One
 * reader and one writer at a time (the broker grants one session of each
 * end), a process serialises its own threads.
 *
 * 'head' and 'tail' count the bytes written and read since the ring was
 * reset, each changed by one end only. A side that waits for the other
 * sets its 'waiting' flag and checks again; the other side, after its
 * change, takes the flag and then wakes it (a signal by way of the
 * broker). So only a change the other side waits for costs a signal.
 *
 * The memory is writeable by both ends: everything read from it is
 * checked, a corrupt header gives wrong data but no access outside.
 *
 * No dependency but the compiler: used by the broker, android_rt and the
 * host test.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _INCLUDE__ANDROID_FIFO__RING_H_
#define _INCLUDE__ANDROID_FIFO__RING_H_

namespace Android_fifo {

	using size_t = __SIZE_TYPE__;
	using u32    = unsigned;
	using u64    = unsigned long long;

	enum : size_t { CAPACITY = 64*1024, PIPE_BUF = 4096 };

	struct Header;
	class  Ring;

	enum : size_t { HEADER_SIZE = 64, DS_SIZE = HEADER_SIZE + CAPACITY };
}


struct Android_fifo::Header
{
	enum : u32 { MAGIC = 0x30464946 };   /* "FIF0" */

	u32 magic;
	u32 capacity;
	u64 head;             /* bytes written, by the writer */
	u64 tail;             /* bytes read, by the reader */
	u32 readers;          /* open ends, by the broker */
	u32 writers;
	u32 writer_seen;      /* a writer opened since the reset, by the broker */
	u32 reader_waiting;   /* the reader waits for data */
	u32 writer_waiting;   /* the writer waits for room */
	u32 reserved[5];
};

static_assert(sizeof(Android_fifo::Header) == Android_fifo::HEADER_SIZE);


class Android_fifo::Ring
{
	private:

		Header        &_h;
		unsigned char *_data;
		size_t const   _cap;    /* local, never taken from the shared header */

		static u64 _load(u64 const &v) { return __atomic_load_n(&v, __ATOMIC_ACQUIRE); }
		static u32 _load(u32 const &v) { return __atomic_load_n(&v, __ATOMIC_ACQUIRE); }

		static size_t _min(size_t a, size_t b) { return a < b ? a : b; }

		void _copy_in(u64 pos, void const *src, size_t n)
		{
			size_t const at    = size_t(pos % _cap);
			size_t const first = _min(n, _cap - at);
			__builtin_memcpy(_data + at, src, first);
			__builtin_memcpy(_data, (unsigned char const *)src + first, n - first);
		}

		void _copy_out(u64 pos, void *dst, size_t n) const
		{
			size_t const at    = size_t(pos % _cap);
			size_t const first = _min(n, _cap - at);
			__builtin_memcpy(dst, _data + at, first);
			__builtin_memcpy((unsigned char *)dst + first, _data, n - first);
		}

		/* take the other side's flag after a change it may wait for */
		static bool _take(u32 &flag)
		{
			__atomic_thread_fence(__ATOMIC_SEQ_CST);
			return __atomic_exchange_n(&flag, 0u, __ATOMIC_SEQ_CST) != 0;
		}

		static void _set(u32 &flag)
		{
			__atomic_store_n(&flag, 1u, __ATOMIC_SEQ_CST);
			__atomic_thread_fence(__ATOMIC_SEQ_CST);
		}

	public:

		/**
		 * \param base  start of the shared memory of 'size' bytes
		 */
		Ring(void *base, size_t size)
		:
			_h(*(Header *)base), _data((unsigned char *)base + HEADER_SIZE),
			_cap(size >= DS_SIZE ? size_t(CAPACITY) : 0)
		{ }

		bool valid() const
		{
			return _cap && _load(_h.magic) == Header::MAGIC && _load(_h.capacity) == _cap;
		}

		/**
		 * Bytes in the ring, the whole ring if the header is corrupt
		 */
		size_t used() const
		{
			u64 const u = _load(_h.head) - _load(_h.tail);
			return u > _cap ? _cap : size_t(u);
		}

		size_t space() const { return _cap - used(); }

		u32  readers()     const { return _load(_h.readers); }
		u32  writers()     const { return _load(_h.writers); }
		bool writer_seen() const { return _load(_h.writer_seen) != 0; }

		/**
		 * No data and none to come: a writer was there and is gone
		 */
		bool eof() const { return used() == 0 && writer_seen() && writers() == 0; }

		/* POLLIN: data or end of file, POLLOUT: room for a PIPE_BUF write */
		bool readable() const { return used() > 0 || eof(); }
		bool writable() const { return space() >= _min(PIPE_BUF, _cap); }

		/**
		 * Whether a write of 'n' bytes makes progress: up to PIPE_BUF bytes
		 * need room for all of them, more need room for one
		 */
		bool room_for(size_t n) const { return space() >= (n <= PIPE_BUF ? n : 1); }

		/**
		 * Write as a pipe does: up to PIPE_BUF bytes all at once or none,
		 * more as much as fits
		 *
		 * \return bytes written, 0 if the caller has to wait for room
		 */
		size_t write(void const *src, size_t n)
		{
			size_t const room = space();
			size_t const len  = (n <= PIPE_BUF) ? (room >= n ? n : 0) : _min(n, room);
			if (!len) return 0;

			u64 const head = __atomic_load_n(&_h.head, __ATOMIC_RELAXED);
			_copy_in(head, src, len);
			__atomic_store_n(&_h.head, head + len, __ATOMIC_RELEASE);
			return len;
		}

		/**
		 * \return bytes read, 0 if the ring is empty
		 */
		size_t read(void *dst, size_t max)
		{
			size_t const len = _min(max, used());
			if (!len) return 0;

			u64 const tail = __atomic_load_n(&_h.tail, __ATOMIC_RELAXED);
			_copy_out(tail, dst, len);
			__atomic_store_n(&_h.tail, tail + len, __ATOMIC_RELEASE);
			return len;
		}

		/*
		 * Waiting: set the flag, check again, then sleep until woken.
		 * After a change: if 'wake_…' returns true, wake the other side.
		 */
		void reader_waits() { _set(_h.reader_waiting); }
		void writer_waits() { _set(_h.writer_waiting); }

		bool wake_reader() { return _take(_h.reader_waiting); }
		bool wake_writer() { return _take(_h.writer_waiting); }

		/*
		 * Broker
		 */

		void reset()
		{
			__builtin_memset(&_h, 0, HEADER_SIZE);
			_h.capacity = u32(_cap);
			__atomic_store_n(&_h.magic, u32(Header::MAGIC), __ATOMIC_RELEASE);
		}

		/* the last reader left: its data goes, as of a Linux pipe */
		void discard() { __atomic_store_n(&_h.tail, _load(_h.head), __ATOMIC_RELEASE); }

		void ends(u32 readers, u32 writers)
		{
			if (writers) __atomic_store_n(&_h.writer_seen, 1u, __ATOMIC_RELEASE);
			__atomic_store_n(&_h.readers, readers, __ATOMIC_RELEASE);
			__atomic_store_n(&_h.writers, writers, __ATOMIC_RELEASE);
		}
};

#endif /* _INCLUDE__ANDROID_FIFO__RING_H_ */
