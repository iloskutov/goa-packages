/*
 * \brief  Host test of demand, fusion, estimate and learning:
 *         c++ -I../src/include test_location.cc && ./a.out
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <location/demand.h>
#include <location/estimate.h>
#include <location/fusion.h>
#include <location/learning.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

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
	CHECK(m.clients == 2);
	CHECK(!strcmp(use_name(m.accuracy), "gnss"));

	/* the repeated request of a client replaces its old one */
	d.request("comaps", 5000, Accuracy::BALANCED, 4000);
	m = d.merged(5000);
	CHECK(m.accuracy == Accuracy::BALANCED);
	CHECK(m.interval_ms == 5000);

	/* comaps lapses at 64 s, weather at 62 s */
	CHECK(d.merged(62500).interval_ms == 5000);
	CHECK(d.merged(62500).clients == 1);
	CHECK(!strcmp(use_name(d.merged(62500).accuracy), "cell"));
	CHECK(d.merged(64500).accuracy == Accuracy::NONE);
	CHECK(d.merged(64500).clients == 0);
	CHECK(!strcmp(use_name(d.merged(64500).accuracy), "none"));
	CHECK(!strcmp(use_name(Accuracy::LOW), "cell"));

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

static Motion motion(uint64_t t_ms, uint64_t steps, double heading_deg, bool stationary)
{
	return Motion { t_ms, steps, heading_deg, stationary };
}

/*
 * A walk seen by GNSS: 'n' seconds from 't_ms' at 1.4 m/s (0.7 m a step,
 * the default) along 'bearing', 2 steps a second from 'steps' on, the
 * phone's heading 'heading'
 */
static void gnss_walk(Fusion &f, uint64_t t_ms, uint64_t steps,
                      double bearing, double heading, unsigned n)
{
	for (unsigned i = 1; i <= n; i++) {
		f.motion(motion(t_ms + i*1000, steps + 2*i, heading, false));
		Fix g = fix(Source::GNSS, 47.0, 8.0, 5, t_ms + i*1000);
		g.has_speed   = true; g.speed_mps   = 1.4;
		g.has_bearing = true; g.bearing_deg = bearing;
		f.update(g);
	}
}

static void test_motion()
{
	Fusion::Config cfg { };

	/*
	 * Walking north from a cell, the heading's offset learned before:
	 * 100 steps of 0.7 m, 10 % of it as error
	 */
	Fusion f { cfg };
	f.motion(motion(0, 1000, 0, false));
	gnss_walk(f, 0, 1000, 0, 0, 10);
	f.clear(Source::GNSS);
	f.update(fix(Source::CELL, 47.0, 8.0, 50, 10000));
	for (unsigned i = 1; i <= 50; i++)
		f.motion(motion(10000 + i*1000, 1020 + 2*i, 0, false));
	Fix b = f.best(60000);
	CHECK(b.source == Source::CELL);
	CHECK(near(distance_m({ 47.0, 8.0 }, b.pos), 70, 0.1));
	CHECK(b.pos.latitude > 47.0);
	CHECK(near(b.accuracy_m, 57, 1e-6));

	/* east: the longitude grows */
	f.motion(motion(61000, 1130, 90, false));
	b = f.best(61000);
	CHECK(b.pos.longitude > 8.0);
	CHECK(near(distance_m({ 47.0, 8.0 }, b.pos), sqrt(70*70 + 7*7), 0.1));

	/* standing still: the accuracy stays */
	for (unsigned i = 62; i <= 310; i++)
		f.motion(motion(i*1000, 1130, 90, true));
	CHECK(near(f.best(310000).accuracy_m, 57.7, 1e-6));

	/* in a vehicle (no steps, not still): min_speed_mps */
	for (unsigned i = 311; i <= 320; i++)
		f.motion(motion(i*1000, 1130, 90, false));
	CHECK(near(f.best(320000).accuracy_m, 57.7 + 2*10, 1e-6));

	/* the motion state stops coming: the time counts again */
	CHECK(near(f.best(340000).accuracy_m, 57.7 + 2*30, 1e-6));

	/* the step length from the GNSS speed while walking: 1.5 m/s, 2 steps/s */
	Fusion g { cfg };
	g.motion(motion(0, 0, 0, false));
	for (unsigned i = 1; i <= 100; i++) {
		Fix gf = fix(Source::GNSS, 47.0, 8.0, 5, i*1000);
		gf.has_speed = true; gf.speed_mps = 1.5;
		g.update(gf);
		g.motion(motion(i*1000, 2*i, 0, false));
	}
	CHECK(near(g.step_m(), 0.75, 0.01));

	/* steps without a heading: no move, all of the walk is error */
	Fusion h { cfg };
	h.motion(motion(0, 0, 0, false));
	h.update(fix(Source::CELL, 47.0, 8.0, 50, 0));
	Motion nh = motion(1000, 10, 0, false);
	nh.has_heading = false;
	h.motion(nh);
	CHECK(h.best(1000).pos.latitude == 47.0);
	CHECK(near(h.best(1000).accuracy_m, 57, 1e-6));

	/* a counter that went back (reboot of the hub) moves nothing */
	g.motion(motion(101000, 5, 0, false));
	CHECK(near(g.step_m(), 0.75, 0.01));

	Fusion r { cfg };
	r.motion(motion(0, 1000, 0, false));
	r.update(fix(Source::CELL, 47.0, 8.0, 50, 0));
	r.motion(motion(1000, 5, 0, false));
	r.motion(motion(2000, 5, 0, true));
	CHECK(r.best(2000).pos.latitude == 47.0);
	CHECK(near(r.best(2000).accuracy_m, 50 + 2*1, 1e-6));   /* the vehicle second */

	/* after a still state, no motion state for longer than the gap: it ages */
	Fusion s { cfg };
	s.motion(motion(0, 0, 0, true));
	s.update(fix(Source::CELL, 47.0, 8.0, 50, 0));
	for (unsigned i = 1; i <= 10; i++)
		s.motion(motion(i*1000, 0, 0, true));
	CHECK(near(s.best(10000).accuracy_m, 50, 1e-6));
	CHECK(near(s.best(30000).accuracy_m, 50 + 2*20, 1e-6));
}

/* the walking direction: the heading plus an offset learned from GNSS */
static void test_heading_offset()
{
	Fusion::Config cfg { };

	auto bearing_of = [] (Position from, Position to) {
		double const east  = (to.longitude - from.longitude)*cos(from.latitude*M_PI/180);
		double const north = to.latitude - from.latitude;
		return atan2(east, north)*180/M_PI; };

	/* no offset known: the steps move nothing, the walk is all error */
	Fusion u { cfg };
	u.motion(motion(0, 0, 0, false));
	u.update(fix(Source::CELL, 47.0, 8.0, 50, 0));
	for (unsigned i = 1; i <= 50; i++)
		u.motion(motion(i*1000, 2*i, 0, false));
	CHECK(u.best(50000).pos.latitude == 47.0);
	CHECK(near(u.best(50000).accuracy_m, 50 + 70, 1e-6));

	/* in a pocket: walking north, the phone's heading east */
	Fusion p { cfg };
	p.motion(motion(0, 0, 0, false));
	gnss_walk(p, 0, 0, 0, 90, 10);
	for (unsigned i = 11; i <= 60; i++)
		p.motion(motion(i*1000, 2*i, 90, false));
	Fix b = p.best(60000);
	CHECK(b.source == Source::GNSS);
	CHECK(near(distance_m({ 47.0, 8.0 }, b.pos), 70, 0.1));
	CHECK(near(bearing_of({ 47.0, 8.0 }, b.pos), 0, 0.1));
	CHECK(near(b.accuracy_m, 5 + 7, 1e-6));

	/* across north: a bearing of 350 and a heading of 10 */
	Fusion w { cfg };
	w.motion(motion(0, 0, 0, false));
	gnss_walk(w, 0, 0, 350, 10, 10);
	for (unsigned i = 11; i <= 60; i++)
		w.motion(motion(i*1000, 2*i, 10, false));
	CHECK(near(bearing_of({ 47.0, 8.0 }, w.best(60000).pos), -10, 0.1));

	/* bearings that disagree teach no offset */
	Fusion x { cfg };
	x.motion(motion(0, 0, 0, false));
	for (unsigned i = 1; i <= 10; i++)
		gnss_walk(x, (i - 1)*1000, 2*(i - 1), (i & 1) ? 0 : 180, 0, 1);
	x.clear(Source::GNSS);
	x.update(fix(Source::CELL, 47.0, 8.0, 50, 10000));
	for (unsigned i = 11; i <= 20; i++)
		x.motion(motion(i*1000, 2*i, 0, false));
	CHECK(x.best(20000).pos.latitude == 47.0);
	CHECK(near(x.best(20000).accuracy_m, 50 + 14, 1e-6));
}

/* the ageing of a fix stays right in the cases of the review of 2026-12-20 */
static void test_aging()
{
	Fusion::Config cfg { };

	/* the speed of a GNSS fix older than max_age no longer ages others */
	Fusion f { cfg };
	Fix g = fix(Source::GNSS, 47.0, 8.0, 5, 0);
	g.has_speed = true; g.speed_mps = 40;
	f.update(g);
	f.update(fix(Source::CELL, 47.0, 8.0, 500, 700*1000));
	CHECK(near(f.best(730*1000).accuracy_m, 500 + 2*30, 1e-6));

	/* time that a later still state takes back never makes it negative */
	Fusion n { cfg };
	n.motion(motion(0, 0, 0, false));
	n.motion(motion(100, 0, 0, false));   /* the first one is only a start */
	Fix v = fix(Source::GNSS, 47.0, 8.0, 5, 600);
	v.has_speed = true; v.speed_mps = 1;
	n.update(v);
	for (unsigned i = 1; i <= 5; i++)
		n.motion(motion(i*1000, 0, 0, true));
	CHECK(n.best(5000).accuracy_m >= 5);

	/* after a GNSS fix of a vehicle, stillness is a smooth ride: it ages */
	Fusion t { cfg };
	t.motion(motion(0, 0, 0, false));
	Fix train = fix(Source::GNSS, 47.0, 8.0, 5, 0);
	train.has_speed = true; train.speed_mps = 55;
	t.update(train);
	for (unsigned i = 1; i <= 60; i++)
		t.motion(motion(i*1000, 0, 0, true));
	CHECK(near(t.best(60000).accuracy_m, 5 + 55*60, 1e-6));
	t.update(fix(Source::CELL, 47.01, 8.0, 900, 59000));
	CHECK(t.best(60000).source == Source::CELL);

	/* a GNSS fix of a walk ends it: stillness keeps the accuracy again */
	Fix walk = fix(Source::GNSS, 47.0, 8.0, 5, 61000);
	walk.has_speed = true; walk.speed_mps = 1.2;
	t.update(walk);
	for (unsigned i = 62; i <= 120; i++)
		t.motion(motion(i*1000, 0, 0, true));
	CHECK(near(t.best(120000).accuracy_m, 5, 1e-6));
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

static void test_learning()
{
	using namespace Learning;

	CHECK(fix_usable(6));
	CHECK(fix_usable(50));
	CHECK(!fix_usable(51));
	CHECK(!fix_usable(0));

	/* the first fix is the cell, with the least range */
	Position const a { 47.3769, 8.5417 };
	Learned_cell c = with_fix({ }, a);
	CHECK(c.samples == 1);
	CHECK(near(c.mean.latitude, a.latitude, 1e-12));
	CHECK(c.spread_m() == 0);
	CHECK(range_m(c) == MIN_RANGE_M);

	/* a second fix 1 km north: the mean between, each fix 500 m away */
	Position const b = offset(a, 0, 1000);
	c = with_fix(c, b);
	CHECK(c.samples == 2);
	CHECK(near(distance_m(c.mean, a), 500, 0.5));
	CHECK(near(c.spread_m(), 500, 0.5));

	/* a fix at the mean: the spread still covers the fixes */
	c = with_fix(c, c.mean);
	CHECK(c.samples == 3);
	CHECK(c.spread_m() >= distance_m(c.mean, a) - 0.5);
	CHECK(c.spread_m() >= distance_m(c.mean, b) - 0.5);

	/* many fixes around a point: the mean converges, the spread stays */
	Learned_cell d { };
	for (unsigned i = 0; i < 100; i++)
		d = with_fix(d, offset(a, (i % 2) ? 300 : -300, 0));
	CHECK(near(distance_m(d.mean, a), 0, 5));
	CHECK(d.spread_m() >= 295 && d.spread_m() < 310);
	CHECK(range_m(d) == MIN_RANGE_M);
}

int main()
{
	test_demand();
	test_fusion();
	test_motion();
	test_aging();
	test_heading_offset();
	test_estimate();
	test_learning();

	if (failed) { printf("%u failed\n", failed); return 1; }
	printf("all passed\n");
	return 0;
}
