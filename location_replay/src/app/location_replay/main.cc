/*
 * \brief  location_replay: a recorded track as the channel 'location'
 * \date   2026-12-19
 *
 * The fake location service of tests without a phone (Qemu, Genode/Linux):
 * it reports the position along a track (ROM, see tool/track_of) every
 * 'period_ms' as the location service does, interpolated between the
 * track's points, with the speed and bearing of the segment. At the end,
 * the track starts over.
 *
 *   + config | track: track | period_ms: 1000 | speedup: 1 | accuracy_m: 5 | source: gnss
 *
 * 'speedup' plays the track faster. It reports without a request.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <base/attached_rom_dataspace.h>
#include <base/heap.h>
#include <libc/component.h>
#include <os/reporter.h>
#include <timer_session/connection.h>

#include <math.h>
#include <stdio.h>
#include <time.h>

namespace Location_replay {

	using namespace Genode;

	struct Point { double t, latitude, longitude, altitude_m; bool has_altitude; };

	struct Main;
}


struct Location_replay::Main : Noncopyable
{
	Main(Main const &) = delete;
	Main &operator = (Main const &) = delete;

	using Value = String<64>;

	Env &_env;

	Heap _heap { _env.ram(), _env.rm() };

	Attached_rom_dataspace _config { _env, "config" };

	Node const _cfg = _config.node();

	Attached_rom_dataspace _track { _env,
		_cfg.attribute_value("track", Value("track")).string() };

	uint64_t const _period_ms  = _cfg.attribute_value("period_ms",  1000ULL);
	double   const _speedup    = _cfg.attribute_value("speedup",    1.0);
	unsigned const _accuracy_m = _cfg.attribute_value("accuracy_m", 5U);
	Value    const _source     = _cfg.attribute_value("source",     Value("gnss"));

	Point   *_points = nullptr;
	unsigned _count  = 0;
	unsigned _at     = 0;    /* the segment of the last report */

	Timer::Connection _timer { _env };

	Expanding_reporter _location { _env, "location", "location" };

	Signal_handler<Main> _tick_handler { _env.ep(), *this, &Main::_handle_tick };

	void _load()
	{
		Node const track = _track.node();
		track.for_each_sub_node("point", [&] (Node const &) { _count++; });
		if (_count < 2) {
			error("track with less than two points");
			return;
		}
		_points = new (_heap) Point[_count];
		unsigned i = 0;
		track.for_each_sub_node("point", [&] (Node const &p) {
			_points[i++] = {
				.t            = p.attribute_value("t", 0.0),
				.latitude     = p.attribute_value("latitude",   0.0),
				.longitude    = p.attribute_value("longitude",  0.0),
				.altitude_m   = p.attribute_value("altitude_m", 0.0),
				.has_altitude = p.has_attribute("altitude_m") }; });
		log("track of ", _count, " points, ", unsigned(_points[_count - 1].t), " s");
	}

	static Value _fmt(char const *f, double v)
	{
		char buf[32];
		snprintf(buf, sizeof(buf), f, v);
		return Value(Cstring(buf));
	}

	static Value _utc()
	{
		time_t const t = time(nullptr);
		struct tm tm { };
		char buf[32] { };
		if (gmtime_r(&t, &tm))
			strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
		return Value(Cstring(buf));
	}

	void _report(double t)
	{
		/* the segment [_at, _at + 1] that contains t, the track's times rise */
		if (t < _points[_at].t) _at = 0;
		while (_at + 2 < _count && _points[_at + 1].t <= t) _at++;

		Point const &a = _points[_at], &b = _points[_at + 1];
		double const dt = b.t - a.t;
		double const f  = dt > 0 ? (t - a.t)/dt : 0;
		double const f1 = f < 0 ? 0 : f > 1 ? 1 : f;

		double const rad = M_PI/180, R = 6371000.0;
		double const lat = a.latitude  + (b.latitude  - a.latitude)*f1;
		double const lon = a.longitude + (b.longitude - a.longitude)*f1;
		double const x   = (b.longitude - a.longitude)*rad*cos((a.latitude + b.latitude)/2*rad)*R;
		double const y   = (b.latitude  - a.latitude)*rad*R;
		double const speed   = dt > 0 ? sqrt(x*x + y*y)/dt : 0;
		double const bearing = fmod(atan2(x, y)/rad + 360, 360);

		_location.generate([&] (Generator &g) {
			g.attribute("utc",        _utc());
			g.attribute("latitude",   _fmt("%.7f", lat));
			g.attribute("longitude",  _fmt("%.7f", lon));
			g.attribute("accuracy_m", _accuracy_m);
			g.attribute("source",     _source);
			if (a.has_altitude && b.has_altitude)
				g.attribute("altitude_m", _fmt("%.1f", a.altitude_m + (b.altitude_m - a.altitude_m)*f1));
			g.attribute("speed_mps",   _fmt("%.2f", speed));
			g.attribute("bearing_deg", _fmt("%.1f", bearing));
		});
	}

	void _handle_tick()
	{
		Libc::with_libc([&] {
			double const duration = _points[_count - 1].t;
			double const played   = double(_timer.elapsed_ms())/1000*_speedup;
			_report(duration > 0 ? fmod(played, duration) : 0);
		});
	}

	Main(Env &env) : _env(env)
	{
		_load();
		if (!_points) return;
		_timer.sigh(_tick_handler);
		_timer.trigger_periodic(_period_ms*1000);
		_handle_tick();
	}
};


void Libc::Component::construct(Libc::Env &env)
{
	static Location_replay::Main main(env);
}
