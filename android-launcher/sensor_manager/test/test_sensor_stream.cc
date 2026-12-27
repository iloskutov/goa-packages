/*
 * \brief  Host test of the sensor stream:
 *         c++ -std=c++20 -I../src test_sensor_stream.cc && ./a.out
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <vector>

#include "sensor_stream.h"

using namespace Sensor_stream;

static unsigned failed;

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failed++; } } while (0)

static constexpr uint64_t MS = 1000000;

enum { ACCEL, LIGHT, MOTION, STEPS };   /* continuous, on-change, one-shot, on-change */

struct Fake : Source
{
	bool     up      = true;
	bool     cached  = false;   /* LIGHT is on for another client */
	bool     can_flush = true;
	uint64_t now     = 1000;
	unsigned changes = 0, flushes = 0;

	bool     ready() const override { return up; }
	unsigned count() const override { return 4; }

	vms_sensor sensor(unsigned i) const override
	{
		vms_sensor s { };
		uint32_t const flags[] { 0, ON_CHANGE << 1, ONE_SHOT << 1 | 1, ON_CHANGE << 1 };
		int32_t  const delay[] { 2000, 0, -1, 0 };
		s.type = i + 1; s.flags = flags[i]; s.min_delay_us = delay[i];
		return s;
	}

	void rate_changed(unsigned) override { changes++; }

	bool latest(unsigned i, vms_record &r) const override
	{
		if (i != LIGHT || !cached) return false;
		r.v.f[0] = 42;
		return true;
	}

	bool flush(unsigned) override { flushes++; return can_flush; }

	uint64_t now_ns() const override { return now; }
};

struct Message { vms_hdr hdr; vms_events events; vms_list list; std::vector<vms_record> records; };

/* one message, read in pieces of 'piece' bytes */
static Message read_message(Stream &s, size_t piece = 4096)
{
	std::vector<uint8_t> bytes;
	Message m { };
	while (s.avail()) {
		std::vector<uint8_t> buf(piece);
		size_t const n = s.read(buf.data(), piece);
		CHECK(n);
		if (!n) return m;
		bytes.insert(bytes.end(), buf.begin(), buf.begin() + long(n));
		if (bytes.size() < sizeof(vms_hdr)) continue;
		memcpy(&m.hdr, bytes.data(), sizeof(m.hdr));
		if (bytes.size() >= m.hdr.length) break;
	}
	CHECK(bytes.size() == m.hdr.length);
	CHECK(!bytes.size() || m.hdr.magic == VMS_MAGIC);
	if (m.hdr.type == VMS_LIST) memcpy(&m.list, bytes.data(), sizeof(m.list));
	if (m.hdr.type == VMS_EVENTS) {
		memcpy(&m.events, bytes.data(), sizeof(m.events));
		m.records.resize((bytes.size() - sizeof(vms_events))/sizeof(vms_record));
		memcpy(m.records.data(), bytes.data() + sizeof(vms_events),
		       m.records.size()*sizeof(vms_record));
	}
	return m;
}

static vms_hello hello() { return { { VMS_MAGIC, VMS_HELLO, sizeof(vms_hello) }, VMS_VERSION, 0 }; }

static vms_set set(unsigned sensor, int64_t period, int64_t latency = 0) {
	return { { VMS_MAGIC, VMS_SET, sizeof(vms_set) }, sensor, 0, period, latency }; }

static vms_flush flush(unsigned sensor) {
	return { { VMS_MAGIC, VMS_FLUSH, sizeof(vms_flush) }, sensor, 0 }; }

static void send(Stream &s, auto const &m) { s.write(&m, sizeof(m)); }

static void start(Stream &s) { send(s, hello()); CHECK(read_message(s).hdr.type == VMS_LIST); }

static bool on(Stream const &s, unsigned i) { int64_t p, l; return s.rate(i, p, l); }

static vms_record value(float v) { vms_record r { }; r.v.f[0] = v; return r; }


static void test_list()
{
	Fake f; f.up = false;
	Stream s { f };
	CHECK(!s.avail());
	send(s, hello());
	CHECK(!s.avail());            /* the sensors are not known yet */
	send(s, set(ACCEL, 1000000));
	CHECK(!on(s, ACCEL));
	f.up = true;
	CHECK(s.avail());
	send(s, set(ACCEL, 1000));    /* does not wait for the list */
	CHECK(s.interval_ns() == 2000000);
	Message const m = read_message(s, 100);
	CHECK(m.hdr.type == VMS_LIST && m.list.count == 4 && m.list.entry_size == 192);
	CHECK(!s.avail());
}

static void test_parser()
{
	Fake f;
	Stream s { f };
	start(s);

	/* byte by byte, after garbage with a magic of a bad length, around an unknown message */
	std::vector<uint8_t> b { 1, 2, 'S', 'S', 'N', 0, 0, 3, 0, 0, 0 };
	auto add = [&] (auto const &m) {
		b.insert(b.end(), (uint8_t const *)&m, (uint8_t const *)&m + sizeof(m)); };
	add(set(ACCEL, 20000000));
	struct { vms_hdr hdr; uint8_t data[100]; } unknown { { VMS_MAGIC, 0x55, 108 }, { } };
	memset(unknown.data, 'S', sizeof(unknown.data));
	add(unknown);
	vms_hdr const empty { VMS_MAGIC, 0x56, 8 };
	add(empty);
	add(set(LIGHT, 1000000));
	for (uint8_t c : b) s.write(&c, 1);
	CHECK(on(s, ACCEL) && on(s, LIGHT));

	/* all at once */
	Stream t { f };
	start(t);
	t.write(b.data(), b.size());
	CHECK(on(t, ACCEL) && on(t, LIGHT));

	/* a sensor that does not exist, a short SET */
	send(t, set(4, 1000)); send(t, set(~0u, 1000));
	vms_set cut = set(ACCEL, 0); cut.hdr.length = 16;
	t.write(&cut, 16);
	CHECK(on(t, ACCEL));
}

static void test_events()
{
	Fake f;
	Stream s { f };
	start(s);
	s.event(ACCEL, 500, value(1));
	CHECK(!s.avail());            /* off */

	send(s, set(ACCEL, 2*MS));
	f.now = 50*MS;
	s.event(ACCEL, 30*MS, value(1));
	s.event(ACCEL, 32*MS, value(2));
	Message m = read_message(s, 50);
	CHECK(m.records.size() == 2 && m.events.base_ns == 30*MS && m.events.now_ns == 50*MS);
	CHECK(m.records[0].time_ns == 0 && m.records[1].time_ns == 2*MS && m.records[0].v.f[0] == 1);
	CHECK(m.events.sequence == 0 && m.events.dropped == 0);

	/* the times of several sensors need not increase */
	send(s, set(STEPS, 1000));
	s.event(ACCEL, 40*MS, value(1));
	s.event(STEPS, 39*MS, value(1));
	m = read_message(s);
	CHECK(m.records.size() == 2 && m.events.base_ns == 39*MS);
	CHECK(m.records[0].time_ns == MS && m.records[1].time_ns == 0);

	/* more than 32 bits of ns, more than a page */
	s.event(ACCEL, 50*MS, value(1));
	s.event(ACCEL, 50*MS + (1ULL << 32), value(2));
	CHECK(read_message(s).records.size() == 1);
	m = read_message(s);
	CHECK(m.records.size() == 1 && m.events.base_ns == 50*MS + (1ULL << 32) && m.events.sequence == 3);
	for (unsigned i = 0; i < 200; i++) s.event(ACCEL, (5000 + i*2)*MS, value(float(i)));
	m = read_message(s);
	CHECK(m.records.size() == 127 && m.hdr.length == 4096);
	m = read_message(s);
	CHECK(m.records.size() == 73 && m.records[72].v.f[0] == 199);
	CHECK(!s.avail());

	/* a new HELLO: everything off, no old events, a message on its way is finished */
	for (unsigned i = 0; i < 200; i++) s.event(ACCEL, (6000 + i*2)*MS, value(0));
	uint8_t half[1000];
	CHECK(s.read(half, sizeof(half)) == 1000);
	send(s, hello());
	CHECK(!on(s, ACCEL));
	uint8_t rest[4096];
	CHECK(s.read(rest, sizeof(rest)) == 3096);
	CHECK(read_message(s).hdr.type == VMS_LIST);
	CHECK(!s.avail());
}

static void test_modes()
{
	Fake f;
	{
		Stream s { f };
		start(s);

		/* one-shot: off after its event */
		send(s, set(MOTION, 1));
		f.changes = 0;
		s.event(MOTION, 1, value(1));
		s.event(MOTION, 2, value(1));
		CHECK(!on(s, MOTION) && f.changes == 1);
		CHECK(read_message(s).records.size() == 1);

		/* on-change: the value another client's sensor has, once */
		send(s, set(LIGHT, 1000));
		CHECK(!s.avail());
		send(s, set(LIGHT, 0));
		f.cached = true;
		send(s, set(LIGHT, 1000));
		send(s, set(LIGHT, 2000));
		Message const m = read_message(s);
		CHECK(m.records.size() == 1 && m.records[0].v.f[0] == 42 && m.records[0].sensor == LIGHT);

		/* the interval of the continuous sensors only, not below the least delay */
		CHECK(s.interval_ns() == 0);
		send(s, set(ACCEL, 1000));
		CHECK(s.interval_ns() == 2000000);
		send(s, set(ACCEL, 20000000, 50000000));
		CHECK(s.interval_ns() == 50000000);

		/* no change, no call of the source */
		f.changes = 0;
		send(s, set(ACCEL, 20000000, 50000000));
		CHECK(f.changes == 0);

		s.close();
		CHECK(f.changes == 2 && !on(s, ACCEL) && !on(s, LIGHT));
	}
}

static void test_flush()
{
	Fake f;
	Stream s { f };
	start(s);
	send(s, set(ACCEL, 20000000));
	s.event(ACCEL, 1, value(1));
	send(s, flush(ACCEL));
	CHECK(f.flushes == 1 && read_message(s).records.size() == 1);
	s.event(ACCEL, 21*MS, value(1));
	s.flushed(ACCEL);
	Message m = read_message(s);
	CHECK(m.records.size() == 2 && m.records[0].flags == 0
	   && m.records[1].flags == VMS_REC_FLUSH_COMPLETE);
	f.can_flush = false;
	send(s, flush(ACCEL));
	m = read_message(s);
	CHECK(m.records.size() == 1 && m.records[0].flags == VMS_REC_FLUSH_COMPLETE);
}

static void test_overflow()
{
	Fake f;
	Stream s { f };
	start(s);
	send(s, set(ACCEL, 20000000));
	send(s, set(STEPS, 1000));
	s.event(ACCEL, 0, value(-1));
	s.event(STEPS, 1, value(7));
	for (unsigned i = 0; i < MAX_EVENTS + 10; i++) s.event(ACCEL, (1 + i)*20*MS, value(float(i)));

	unsigned n = 0, steps = 0;
	float expected = 11;          /* -1 and 0...10 are gone */
	Message m { };
	while (s.avail()) {
		m = read_message(s);
		for (vms_record const &r : m.records) {
			n++;
			if (r.sensor == STEPS) { steps++; continue; }
			CHECK(r.v.f[0] == expected);
			expected += 1;
		}
	}
	CHECK(n == MAX_EVENTS && steps == 1 && m.events.dropped == 12);
	CHECK(expected == float(MAX_EVENTS + 10));
}

/* a sensor of 50 Hz for clients that want less */
static void test_thinning()
{
	auto events = [] (uint64_t period, uint64_t source) {
		Fake f;
		Stream s { f };
		start(s);
		send(s, set(ACCEL, int64_t(period)));
		for (uint64_t t = 1000*MS; t < 11000*MS; t += source) s.event(ACCEL, t, value(0));
		unsigned n = 0;
		while (s.avail()) n += unsigned(read_message(s).records.size());
		return n;
	};
	CHECK(events( 20*MS, 20*MS) == 500);
	CHECK(events( 20*MS, 19500000) == 513);   /* a sensor that is a bit fast */
	CHECK(events( 20*MS, 17066000) == 586);
	CHECK(events( 50*MS, 20*MS) == 200);
	CHECK(events(200*MS, 20*MS) == 51);      /* the second one 20 ms early */
	CHECK(events( 31*MS, 20*MS) == 323);
	CHECK(events( 10*MS, 20*MS) == 500);      /* not faster than the sensor */
}

int main()
{
	test_list();
	test_parser();
	test_events();
	test_modes();
	test_flush();
	test_overflow();
	test_thinning();
	printf(failed ? "%u checks failed\n" : "all passed\n", failed);
	return failed != 0;
}
