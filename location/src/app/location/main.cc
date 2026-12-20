/*
 * \brief  location: the position of the phone for all apps, from GNSS
 *         and cells
 * \date   2026-12-19
 *
 * Apps ask for positions on the channel 'location_request' and read them
 * from the channel 'location' (see README):
 *
 *   location_request | seq: 3 | client: maps | interval_ms: 1000 | accuracy: high
 *
 *   location | utc: 2026-12-19 09:18:13 | latitude: 47.3769000
 *            | longitude: 8.5417000 | accuracy_m: 6 | source: gnss
 *            | altitude_m: 410.0 | geoid_separation_m: 48.0
 *            | speed_mps: 1.20 | bearing_deg: 84.0
 *
 * What the service uses for its clients, at each change, for the status
 * of location (channel 'location_state'):
 *
 *   location_state | use: gnss | clients: 2
 *
 * 'use' is none without a live request, gnss for a request of 'high',
 * else cell.
 *
 * The service merges the live requests (demand.h) and runs the sources
 * the merged one needs: GNSS for 'high' (its request 'gnss_request' to
 * gnss_nmea), the cells of the modem for every request (the channel
 * 'cell_info_request' to rild_modem, whose cells 'cell_location' turns
 * into 'cell_position'), and the motion state of sensor_manager for every
 * request (the channel 'motion_state_request'), which moves an older fix
 * by the steps walked (fusion.h). The best position of the sources (fusion.h) is
 * reported at the merged interval, 'source: none' without a position while
 * there is a request; without a request, the last report stays.
 * A position from the cells carries the credit of their database, its
 * 'attribution' node (attribution.h).
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <base/attached_rom_dataspace.h>
#include <libc/component.h>
#include <os/reporter.h>
#include <timer_session/connection.h>

#include <stdio.h>
#include <time.h>

#include <location/attribution.h>
#include <location/demand.h>
#include <location/fusion.h>

namespace Location {

	using namespace Genode;

	struct Main;
}


struct Location::Main
{
	using Value = String<64>;

	Env &_env;

	Attached_rom_dataspace _config { _env, "config" };

	Node const _cfg = _config.node();

	bool const _verbose = _cfg.attribute_value("verbose", false);

	/* a request is live this long after the client last repeated it */
	Demand _demand { _cfg.attribute_value("idle_timeout_s", 60U)*1000ULL };

	Fusion _fusion { Fusion::Config {
		.fresh_ms      = _cfg.attribute_value("fresh_ms", 3000ULL),
		.max_age_ms    = _cfg.attribute_value("max_age_s", 600ULL)*1000,
		.min_speed_mps = _cfg.attribute_value("min_speed_mps", 2.0) } };

	/* sources are asked again this often while they are needed */
	enum { REPEAT_MS = 30*1000 };

	Timer::Connection _timer { _env };

	uint64_t _now_ms() { return _timer.elapsed_ms(); }

	Expanding_reporter _location     { _env, "location",          "location" };
	Expanding_reporter _state        { _env, "location_state",    "location_state" };
	Expanding_reporter _gnss_request { _env, "gnss_request",      "gnss_request" };
	Expanding_reporter _cell_request { _env, "cell_info_request", "cell_info_request" };
	Expanding_reporter _motion_request { _env, "motion_state_request", "motion_state_request" };

	unsigned _gnss_seq = 0, _cell_seq = 0, _motion_seq = 0;
	uint64_t _gnss_asked_ms = 0, _cell_asked_ms = 0, _motion_asked_ms = 0;
	bool     _gnss_asked = false, _cell_asked = false, _motion_asked = false;

	Demand::Merged _merged { Accuracy::NONE, 0, 0 };
	Source         _source = Source::NONE;

	static void _ask(Expanding_reporter &r, unsigned &seq)
	{
		r.generate([&] (Generator &g) { g.attribute("seq", ++seq); });
	}

	/* ask a source at once when it becomes needed, then every REPEAT_MS */
	void _ask_sources(uint64_t now)
	{
		auto ask = [&] (bool wanted, bool &asked, uint64_t &asked_ms,
		                Expanding_reporter &r, unsigned &seq) {
			if (!wanted) { asked = false; return; }
			if (asked && now - asked_ms < REPEAT_MS) return;
			_ask(r, seq);
			asked    = true;
			asked_ms = now;
		};
		ask(_merged.accuracy == Accuracy::HIGH, _gnss_asked, _gnss_asked_ms,
		    _gnss_request, _gnss_seq);
		ask(_merged.accuracy != Accuracy::NONE, _cell_asked, _cell_asked_ms,
		    _cell_request, _cell_seq);
		ask(_merged.accuracy != Accuracy::NONE, _motion_asked, _motion_asked_ms,
		    _motion_request, _motion_seq);
	}

	static Value _fmt(char const *f, double v)
	{
		char buf[32];
		snprintf(buf, sizeof(buf), f, v);
		return Value(Cstring(buf));
	}

	/* the UTC of a fix that arrived 'age_ms' ago */
	static Value _utc(uint64_t age_ms)
	{
		time_t const t = time(nullptr) - time_t(age_ms/1000);
		struct tm tm { };
		char buf[32] { };
		if (gmtime_r(&t, &tm))
			strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
		return Value(Cstring(buf));
	}

	void _report(uint64_t now)
	{
		Fix const f = _fusion.best(now);

		if (f.source != _source) {
			if (f.valid())
				log("source ", name(f.source), ", accuracy ", unsigned(f.accuracy_m), " m");
			else
				log("source none");
			_source = f.source;
		}

		/* no position: the apps must not take the last one as current */
		if (!f.valid()) {
			_location.generate([&] (Generator &g) {
				g.attribute("utc",    _utc(0));
				g.attribute("source", name(Source::NONE)); });
			return;
		}

		_location.generate([&] (Generator &g) {
			g.attribute("utc",        _utc(now - f.t_ms));
			g.attribute("latitude",   _fmt("%.7f", f.pos.latitude));
			g.attribute("longitude",  _fmt("%.7f", f.pos.longitude));
			g.attribute("accuracy_m", unsigned(f.accuracy_m + 0.5));
			g.attribute("source",     name(f.source));
			if (f.has_altitude) g.attribute("altitude_m",  _fmt("%.1f", f.altitude_m));
			if (f.has_geoid_separation)
				g.attribute("geoid_separation_m", _fmt("%.1f", f.geoid_separation_m));
			if (f.has_speed)    g.attribute("speed_mps",   _fmt("%.2f", f.speed_mps));
			if (f.has_bearing)  g.attribute("bearing_deg", _fmt("%.1f", f.bearing_deg));
			if (f.source == Source::CELL) _cell_attribution.generate(g);
		});
	}

	Signal_handler<Main> _tick_handler { _env.ep(), *this, &Main::_handle_tick };

	bool _state_reported = false;

	void _update_demand(uint64_t now)
	{
		Demand::Merged const m = _demand.merged(now);
		if (m.accuracy != _merged.accuracy || m.interval_ms != _merged.interval_ms)
			log("demand ", name(m.accuracy), m.accuracy != Accuracy::NONE
			    ? String<32>(", every ", m.interval_ms, " ms") : String<32>());
		if (!_state_reported || use_name(m.accuracy) != use_name(_merged.accuracy)
		 || m.clients != _merged.clients)
			_state.generate([&] (Generator &g) {
				g.attribute("use",     use_name(m.accuracy));
				g.attribute("clients", m.clients); });
		_state_reported = true;
		_merged = m;
		_ask_sources(now);
	}

	/* report at the merged interval while there is a request */
	void _handle_tick()
	{
		Libc::with_libc([&] {
			uint64_t const now = _now_ms();
			_update_demand(now);
			if (_merged.accuracy == Accuracy::NONE)
				return;
			_report(now);
			_timer.trigger_once(_merged.interval_ms*1000ULL);
		});
	}

	Attached_rom_dataspace _request { _env, "location_request" };

	Signal_handler<Main> _request_handler { _env.ep(), *this, &Main::_handle_request };

	/*
	 * Any new content is a request. The content found at the start is an
	 * old one: a client that still needs positions repeats it within 30 s.
	 */
	void _handle_request()
	{
		_request.update();
		Node const r = _request.node();
		if (!r.has_type("location_request"))
			return;

		_add_request(r.attribute_value("client", Value("unnamed")),
		             r.attribute_value("interval_ms", 1000U),
		             r.attribute_value("accuracy", Value("balanced")));
	}

	void _add_request(Value const &client, unsigned interval_ms, Value const &acc)
	{
		if (_verbose)
			log("request of ", client, ": ", acc, ", every ", interval_ms, " ms");

		Demand::Merged const before = _merged;
		_demand.request(client.string(), interval_ms, accuracy_of(acc.string()), _now_ms());
		Demand::Merged const after = _demand.merged(_now_ms());

		/* a new or faster demand reports at once, else the tick keeps its pace */
		if (before.accuracy == Accuracy::NONE || after.interval_ms < before.interval_ms)
			_handle_tick();
		else
			Libc::with_libc([&] { _update_demand(_now_ms()); });
	}

	/*
	 * The requests of clients of the GNSS (channel 'gnss_request',
	 * gnss_client/request.h) count as one client of 'high', until they ask
	 * on 'location_request'
	 */
	Attached_rom_dataspace _gnss_client_request { _env, "gnss_request" };

	Signal_handler<Main> _gnss_client_handler { _env.ep(), *this, &Main::_handle_gnss_client };

	void _handle_gnss_client()
	{
		_gnss_client_request.update();
		if (_gnss_client_request.node().has_type("gnss_request"))
			_add_request("gnss_client", 1000, "high");
	}

	Attached_rom_dataspace _gnss { _env, "gnss_state" };

	Signal_handler<Main> _gnss_handler { _env.ep(), *this, &Main::_handle_gnss };

	void _handle_gnss()
	{
		_gnss.update();
		Node const s = _gnss.node();

		Value const fix = s.attribute_value("fix", Value("none"));
		if (fix == "none" || !s.has_attribute("latitude"))
			return;

		Fix f { };
		f.source     = Source::GNSS;
		f.pos        = { s.attribute_value("latitude", 0.0), s.attribute_value("longitude", 0.0) };
		f.accuracy_m = gnss_accuracy_m(s.attribute_value("hdop", 0.0));
		f.t_ms       = _now_ms();

		f.has_altitude = s.has_attribute("altitude_m");
		f.has_speed    = s.has_attribute("speed_mps");
		f.has_bearing  = s.has_attribute("bearing_deg");
		f.altitude_m   = s.attribute_value("altitude_m",  0.0);
		f.speed_mps    = s.attribute_value("speed_mps",   0.0);
		f.bearing_deg  = s.attribute_value("bearing_deg", 0.0);

		f.has_geoid_separation = s.has_attribute("geoid_separation_m");
		f.geoid_separation_m   = s.attribute_value("geoid_separation_m", 0.0);

		_fusion.update(f);
	}

	/* the credit of the database of the last position of the cells */
	Attribution _cell_attribution { };

	/* the motion state of sensor_manager: steps, heading, stillness */
	Attached_rom_dataspace _motion { _env, "motion_state" };

	Signal_handler<Main> _motion_handler { _env.ep(), *this, &Main::_handle_motion };

	void _handle_motion()
	{
		_motion.update();
		Node const m = _motion.node();
		if (!m.has_type("motion_state") || !m.has_attribute("steps"))
			return;

		_fusion.motion(Motion {
			.t_ms        = _now_ms(),
			.steps       = m.attribute_value("steps", 0ULL),
			.heading_deg = m.attribute_value("heading_deg", 0.0),
			.still       = m.attribute_value("still", false),
			/* a heading the sensor calls unreliable is none */
			.has_heading = m.has_attribute("heading_deg")
			            && m.attribute_value("heading_accuracy", 3) != 0 });
	}

	Attached_rom_dataspace _cell { _env, "cell_position" };

	Signal_handler<Main> _cell_handler { _env.ep(), *this, &Main::_handle_cell };

	/*
	 * 'network_position' of cell_location, or none: no known cell in
	 * reach. The last cell fix then ages out as an old GNSS fix does, with
	 * the credit of its database.
	 */
	void _handle_cell()
	{
		_cell.update();
		Node const p = _cell.node();
		if (!p.has_attribute("latitude") || !p.has_attribute("longitude")
		 || !p.has_attribute("accuracy_m"))
			return;

		_cell_attribution = Attribution::of(p);
		Fix f { };
		f.source     = Source::CELL;
		f.pos        = { p.attribute_value("latitude", 0.0), p.attribute_value("longitude", 0.0) };
		f.accuracy_m = p.attribute_value("accuracy_m", 0.0);
		f.t_ms       = _now_ms();
		_fusion.update(f);
	}

	Main(Env &env) : _env(env)
	{
		_timer.sigh(_tick_handler);
		_request.sigh(_request_handler);
		_gnss_client_request.sigh(_gnss_client_handler);
		_gnss.sigh(_gnss_handler);
		_cell.sigh(_cell_handler);
		_motion.sigh(_motion_handler);

		/* the position the cells' source reported before the start */
		_handle_cell();

		/* the state before any request */
		_update_demand(_now_ms());
	}
};


void Libc::Component::construct(Libc::Env &env)
{
	Libc::with_libc([&] { static Location::Main main(env); });
}
