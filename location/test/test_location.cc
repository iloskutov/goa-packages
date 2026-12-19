/*
 * \brief  Host test of demand, fusion and estimate:
 *         c++ -I../src/include test_location.cc && ./a.out
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <location/demand.h>
#include <location/estimate.h>
#include <location/fusion.h>
#include <stdio.h>

using namespace Location;

static unsigned failed;

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failed++; } } while (0)

static bool near(double a, double b, double eps) { return fabs(a - b) < eps; }

static void test_demand()
{
	Demand d { 60*1000 };

	CHECK(d.merged(0).accuracy == Accuracy::NONE);

	d.request("comaps", 1000, Accuracy::HIGH, 1000);
	d.request("weather", 60000, Accuracy::LOW, 2000);
	Demand::Merged m = d.merged(3000);
	CHECK(m.accuracy == Accuracy::HIGH);
	CHECK(m.interval_ms == 1000);

	/* the repeated request of a client replaces its old one */
	d.request("comaps", 5000, Accuracy::BALANCED, 4000);
	m = d.merged(5000);
	CHECK(m.accuracy == Accuracy::BALANCED);
	CHECK(m.interval_ms == 5000);

	/* comaps lapses at 64 s, weather at 62 s */
	CHECK(d.merged(62500).interval_ms == 5000);
	CHECK(d.merged(64500).accuracy == Accuracy::NONE);

	/* too short an interval is raised */
	d.request("game", 1, Accuracy::HIGH, 70000);
	CHECK(d.merged(70000).interval_ms == Demand::MIN_INTERVAL_MS);

	/* more clients than entries: the oldest gives way */
	Demand e { 60*1000 };
	char name[8];
	for (unsigned i = 0; i < Demand::MAX_CLIENTS + 1; i++) {
		snprintf(name, sizeof(name), "c%u", i);
		e.request(name, 1000 + i, Accuracy::LOW, i);
	}
	CHECK(e.merged(100).interval_ms == 1001);

	CHECK(accuracy_of("high") == Accuracy::HIGH);
	CHECK(accuracy_of("low") == Accuracy::LOW);
	CHECK(accuracy_of("whatever") == Accuracy::BALANCED);
}

static Fix fix(Source s, double lat, double lon, double acc, uint64_t t)
{
	Fix f { };
	f.source = s; f.pos = { lat, lon }; f.accuracy_m = acc; f.t_ms = t;
	return f;
}

static void test_fusion()
{
	Fusion f { Fusion::Config { } };

	CHECK(!f.best(0).valid());

	/* a fresh GNSS fix wins over a cell */
	Fix g = fix(Source::GNSS, 47.0, 8.0, 5, 1000);
	g.has_speed = true; g.speed_mps = 30;    /* a train */
	f.update(g);
	f.update(fix(Source::CELL, 47.01, 8.0, 900, 1500));
	CHECK(f.best(2000).source == Source::GNSS);
	CHECK(f.best(2000).accuracy_m == 5);

	/* in the tunnel: GNSS ages at 30 m/s, 10 s later 305 m < 900 m */
	Fix b = f.best(11000);
	CHECK(b.source == Source::GNSS);
	CHECK(near(b.accuracy_m, 305, 1e-6));

	/* 40 s later 1205 m: the cell of 1500 ms, aged 39.5 s: 2085 m, still worse */
	CHECK(f.best(41000).source == Source::GNSS);

	/* a new cell beats the old fix */
	f.update(fix(Source::CELL, 47.02, 8.0, 900, 41000));
	b = f.best(42000);
	CHECK(b.source == Source::CELL);
	CHECK(near(b.accuracy_m, 930, 1e-6));

	/* without a GNSS speed, the phone moves at least min_speed_mps */
	Fusion w { Fusion::Config { } };
	w.update(fix(Source::CELL, 47.0, 8.0, 40, 0));
	CHECK(near(w.best(10000).accuracy_m, 60, 1e-6));

	/* too old: nothing */
	CHECK(!w.best(601*1000).valid());

	w.clear(Source::CELL);
	CHECK(!w.best(20000).valid());

	CHECK(gnss_accuracy_m(1.2) == 6);
	CHECK(gnss_accuracy_m(0.4) == 3);
	CHECK(gnss_accuracy_m(0) == 50);
}

static void test_estimate()
{
	/* Zürich HB and a cell 1 km to the north, equal signals */
	Transmitter t[] {
		{ { 47.3780, 8.5400 }, 500, weight_of_dbm(-95) },
		{ { 47.3870, 8.5400 }, 800, weight_of_dbm(-95) },
	};
	CHECK(near(distance_m(t[0].pos, t[1].pos), 1000.8, 1));

	Estimate e = estimate(t, 1);
	CHECK(e.valid && e.count == 1);
	CHECK(e.accuracy_m == 500);
	CHECK(e.pos.latitude == 47.3780);

	e = estimate(t, 2);
	CHECK(near(e.pos.latitude, 47.3825, 1e-9));
	CHECK(near(e.accuracy_m, 500.4, 0.1));    /* the spread: half the 1000.8 m */

	/* a stronger signal pulls the mean: 20 dB more, 10 times the weight */
	t[1].weight = weight_of_dbm(-75);
	e = estimate(t, 2);
	CHECK(near(e.pos.latitude, 47.3780 + 0.009*10/11, 1e-9));

	/* far apart: the spread is the accuracy */
	Transmitter far[] {
		{ { 47.0, 8.0 }, 500, 1 },
		{ { 47.1, 8.0 }, 500, 1 },
	};
	e = estimate(far, 2);
	CHECK(near(e.accuracy_m, 5559.7, 1));

	CHECK(!estimate(t, 0).valid);
}

int main()
{
	test_demand();
	test_fusion();
	test_estimate();

	if (failed) { printf("%u failed\n", failed); return 1; }
	printf("all passed\n");
	return 0;
}
