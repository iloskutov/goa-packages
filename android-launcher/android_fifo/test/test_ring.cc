/*
 * \brief  Host test of the fifo ring:
 *         c++ -std=c++20 -O1 -g -fsanitize=thread -I../src/include test_ring.cc -o <dir>/test_ring && <dir>/test_ring
 *
 * Unit checks of the pipe semantics and of a corrupt header, then a writer
 * and a reader thread with the wait protocol of android_rt: each side waits
 * on a generation counter, as 'io_wait', which the other side's wakeup
 * (the broker's signal) bumps. Framed messages of random sizes, every byte
 * checked; a lost wakeup shows as a timeout.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <android_fifo/ring.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

using namespace Android_fifo;

static unsigned failed, checks;

#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failed++; } } while (0)

struct Shared
{
	alignas(64) unsigned char mem[DS_SIZE] { };
	Ring broker { mem, sizeof(mem) };
	Shared() { broker.reset(); }
};


static void unit()
{
	Shared s;
	Ring r { s.mem, sizeof(s.mem) };
	CHECK(r.valid());
	CHECK(!Ring(s.mem, DS_SIZE - 1).valid());
	CHECK(r.used() == 0 && r.space() == CAPACITY);
	CHECK(!r.readable() && r.writable() && !r.eof());

	/* no writer yet: empty, not the end */
	s.broker.ends(1, 0);
	CHECK(!r.eof() && !r.readable());

	s.broker.ends(1, 1);
	char buf[2*PIPE_BUF];
	for (unsigned i = 0; i < sizeof(buf); i++) buf[i] = char(i * 7);

	CHECK(r.write(buf, 0) == 0);
	CHECK(r.write(buf, 100) == 100 && r.used() == 100 && r.readable());
	char out[2*PIPE_BUF] { };
	CHECK(r.read(out, 40) == 40 && !memcmp(out, buf, 40));
	CHECK(r.read(out, 1000) == 60 && !memcmp(out, buf + 40, 60));
	CHECK(r.read(out, 10) == 0 && !r.readable());

	/* fill to PIPE_BUF - 1 bytes of room: a PIPE_BUF write is all or nothing */
	size_t const fill = CAPACITY - PIPE_BUF + 1;
	std::vector<char> big(fill, 'x');
	CHECK(r.write(big.data(), PIPE_BUF) == PIPE_BUF);
	CHECK(r.read(out, PIPE_BUF) == PIPE_BUF);
	size_t put = 0;
	while (put < fill) put += r.write(big.data() + put, fill - put > PIPE_BUF ? PIPE_BUF : fill - put);
	CHECK(r.space() == PIPE_BUF - 1 && !r.writable());
	CHECK(r.write(buf, PIPE_BUF) == 0);
	CHECK(r.write(buf, 10) == 10);
	/* a write beyond PIPE_BUF takes what fits */
	CHECK(r.write(buf, sizeof(buf)) == PIPE_BUF - 11);
	CHECK(r.space() == 0 && r.write(buf, 1) == 0);

	/*
	 * 'room_for' says whether a write would make progress, as 'write'
	 * decides it: a blocked writer waits exactly while it is false
	 */
	{
		Shared t;
		Ring w { t.mem, sizeof(t.mem) };
		t.broker.ends(1, 1);
		std::vector<char> data(CAPACITY + PIPE_BUF, 'y');
		std::vector<char> drain(CAPACITY);
		size_t const rooms[] { 0, 1, PIPE_BUF - 1, PIPE_BUF, PIPE_BUF + 1 };
		size_t const sizes[] { 1, PIPE_BUF - 1, PIPE_BUF, PIPE_BUF + 1, 3*PIPE_BUF };
		for (size_t room : rooms) {
			for (size_t n : sizes) {
				w.read(drain.data(), CAPACITY);
				size_t left = CAPACITY - room;
				while (left) left -= w.write(data.data(), left > PIPE_BUF ? PIPE_BUF : left);
				CHECK(w.space() == room);
				bool const room_for = w.room_for(n);
				CHECK(room_for == (w.write(data.data(), n) > 0));
			}
		}
	}

	/* wrap around: drain, write across the end, read back */
	std::vector<char> sink(CAPACITY);
	CHECK(r.read(sink.data(), CAPACITY) == CAPACITY && r.used() == 0);
	CHECK(r.write(buf, 3000) == 3000);
	CHECK(r.read(out, 3000) == 3000 && !memcmp(out, buf, 3000));

	/* the writer leaves: the data first, then the end */
	CHECK(r.write(buf, 5) == 5);
	s.broker.ends(1, 0);
	CHECK(!r.eof() && r.readable());
	CHECK(r.read(out, 10) == 5);
	CHECK(r.eof() && r.readable());

	/* flags: taken once */
	r.reader_waits();
	CHECK(r.wake_reader() && !r.wake_reader());
	CHECK(!r.wake_writer());

	/* corrupt header: bounded, no access outside */
	Header &h = *(Header *)s.mem;
	h.head = h.tail + 10*CAPACITY;
	CHECK(r.used() == CAPACITY && r.space() == 0);
	CHECK(r.read(sink.data(), CAPACITY) == CAPACITY);
	h.tail = ~0ull - 3; h.head = 5;   /* wraps within the 64-bit counters */
	CHECK(r.used() == 9 && r.read(out, 100) == 9);
	h.magic = 0;
	CHECK(!r.valid());
}


/* a side's 'io_wait': a generation bumped by the other side's wakeup */
struct Waiter
{
	std::mutex m; std::condition_variable cv; unsigned gen = 0;

	unsigned generation() { std::lock_guard g(m); return gen; }

	void notify() { { std::lock_guard g(m); gen++; } cv.notify_all(); }

	bool wait(unsigned seen)
	{
		std::unique_lock g(m);
		return cv.wait_for(g, std::chrono::seconds(5), [&] { return gen != seen; });
	}
};


static void threads(unsigned messages, unsigned pause_every)
{
	Shared s;
	s.broker.ends(1, 1);
	Waiter reader_side, writer_side;
	unsigned lost = 0;
	std::mutex lost_mutex;
	unsigned long wakeups = 0, writer_wakeups = 0;

	/* every 'pause_every' messages one side yields a while, alternately */
	auto pause = [&] (unsigned i, unsigned side) {
		if (pause_every && i % pause_every == 0 && (i / pause_every) % 2 == side)
			std::this_thread::sleep_for(std::chrono::milliseconds(30));
	};

	std::thread writer([&] {
		Ring r { s.mem, sizeof(s.mem) };
		unsigned seed = 1;
		unsigned char msg[4 + 600];
		for (unsigned i = 0; i < messages; i++) {
			seed = seed * 1103515245 + 12345;
			unsigned const len = 1 + (seed >> 16) % 600;
			memcpy(msg, &len, 4);
			for (unsigned k = 0; k < len; k++) msg[4 + k] = (unsigned char)(i + k);
			pause(i, 0);
			for (;;) {
				unsigned const gen = writer_side.generation();
				if (r.write(msg, 4 + len)) {
					if (r.wake_reader()) { wakeups++; reader_side.notify(); }
					break;
				}
				r.writer_waits();
				if (r.space() >= 4 + len) continue;
				if (!writer_side.wait(gen)) { std::lock_guard g(lost_mutex); lost++; return; }
			}
		}
		s.broker.ends(1, 0);
		if (r.wake_reader()) reader_side.notify();
		reader_side.notify();   /* the broker signals the end to the reader */
	});

	std::thread reader([&] {
		Ring r { s.mem, sizeof(s.mem) };
		unsigned got = 0;
		auto read_exact = [&] (void *dst, size_t n) -> bool {
			size_t done = 0;
			while (done < n) {
				unsigned const gen = reader_side.generation();
				size_t const k = r.read((char *)dst + done, n - done);
				if (k) {
					done += k;
					if (r.wake_writer()) { writer_wakeups++; writer_side.notify(); }
					continue;
				}
				if (r.eof()) return false;
				r.reader_waits();
				if (r.readable()) continue;
				if (!reader_side.wait(gen)) { std::lock_guard g(lost_mutex); lost++; return false; }
			}
			return true;
		};
		unsigned char body[600];
		for (;;) {
			unsigned len = 0;
			if (!read_exact(&len, 4)) break;
			CHECK(len >= 1 && len <= 600);
			if (!read_exact(body, len)) { CHECK(!"short body"); break; }
			bool ok = true;
			for (unsigned k = 0; k < len; k++) ok &= body[k] == (unsigned char)(got + k);
			CHECK(ok);
			got++;
			pause(got, 1);
		}
		CHECK(got == messages);
	});

	writer.join(); reader.join();
	CHECK(lost == 0);
	printf("threads: %u messages, pause every %u, wakeups: reader %lu, writer %lu\n",
	       messages, pause_every, wakeups, writer_wakeups);
	CHECK(!pause_every || (wakeups && writer_wakeups));
}


int main()
{
	unit();
	threads(200000, 0);
	threads(100000, 4999);
	printf("ring: %u checks, %u failed\n", checks, failed);
	return failed ? 1 : 0;
}
