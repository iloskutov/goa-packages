/*
 * \brief  gnss_nmea: the GNSS state from the NMEA output of the phone's gpsd
 * \date   2026-12-14
 *
 * gpsd computes fixes only on request. Without Android's GNSS HAL, the
 * request is a job of gpsd's config, started over its control pipe with
 * the sentence "$pglirm,start_brm,<config>,<job>". gpsd writes NMEA to its
 * NMEA pipe, which this component reads and reports as 'gnss_state' (see
 * README). Both pipes are rings of the Android_fifo broker shared with
 * gpsd: the control pipe stays open, the NMEA arrives by signal at the
 * entrypoint.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <base/attached_rom_dataspace.h>
#include <libc/component.h>
#include <os/reporter.h>
#include <timer_session/connection.h>
#include <util/string.h>

#include <stdio.h>
#include <time.h>

#include "fifo_end.h"
#include "nmea.h"

namespace Gnss_nmea {

	using namespace Genode;

	struct Main;
}


struct Gnss_nmea::Main
{
	using Path  = String<128>;
	using Value = String<64>;

	Env &_env;

	Attached_rom_dataspace _config { _env, "config" };

	/* names of the fifos at the broker, as of gpsd's loader config */
	Value const _ctrl     = _config.node().attribute_value("ctrl", Value("glgpsctrl"));
	Value const _nmea     = _config.node().attribute_value("nmea", Value("nmea_out"));
	Path  const _brm_file = _config.node().attribute_value("brm_file", Path("/etc/gps.xml"));
	Value const _job      = _config.node().attribute_value("job", Value("Periodic"));
	bool  const _verbose  = _config.node().attribute_value("verbose", false);

	/* the job stops this long after the last request of a client */
	unsigned const _idle_timeout_s =
		_config.node().attribute_value("idle_timeout_s", 60U);

	Expanding_reporter _reporter { _env, "gnss_state", "gnss_state" };

	Nmea::Parser _parser { };

	Signal_handler<Main> _nmea_handler { _env.ep(), *this, &Main::_handle_nmea };

	Fifo_end _ctrl_fifo { _env, _ctrl, Fifo_end::Session::WRITER, Signal_context_capability() };
	Fifo_end _nmea_fifo { _env, _nmea, Fifo_end::Session::READER, _nmea_handler };

	static Value _fmt(char const *format, double v)
	{
		char buf[32];
		snprintf(buf, sizeof(buf), format, v);
		return Value(Cstring(buf));
	}

	/*
	 * "$pglirm,start_brm,<file>,<job>": the address in lower case and no
	 * checksum, gpsd would take it as part of the job name
	 */
	void _control(char const *command)
	{
		char sentence[256];
		int const len = snprintf(sentence, sizeof(sentence), "$pglirm,%s,%s,%s\r\n",
		                         command, _brm_file.string(), _job.string());

		/* never waits: a gpsd that hangs must not stop this component */
		if (!_ctrl_fifo.write(sentence, size_t(len)))
			error("the control pipe ", _ctrl, " is full");
		log(Cstring(command), " of job '", _job, "' of ", _brm_file, " requested");
	}

	static uint64_t _now_ms()
	{
		timespec t { };
		clock_gettime(CLOCK_MONOTONIC, &t);
		return uint64_t(t.tv_sec)*1000 + uint64_t(t.tv_nsec)/1000000;
	}

	static uint64_t _now_s()
	{
		timespec t { };
		clock_gettime(CLOCK_MONOTONIC, &t);
		return uint64_t(t.tv_sec);
	}

	/*
	 * The time of the system (the phone's RTC) as gpsd's reference time,
	 * "$pglirm,ref_time,utc,<ms since 1970>,unc_ms,<ms>": after a reset of
	 * the phone, the receiver does not know the time, and without it gpsd
	 * can neither use the LTO file nor search for the satellites in view.
	 * Android's framework gives gpsd the time the same way. gpsd takes it
	 * only from its running engine, so it is sent with the first NMEA of a
	 * job. A clock before 2026 is not set, nothing is sent then.
	 */
	enum : uint64_t { TIME_UNC_MS = 1000, MIN_PLAUSIBLE_S = 1767225600 };

	bool _time_pending = false;

	void _inject_time()
	{
		/* the RTC is read via libc's VFS, also from a signal handler */
		timespec t { };
		int ret = -1;
		Libc::with_libc([&] { ret = clock_gettime(CLOCK_REALTIME, &t); });
		if (ret != 0 || uint64_t(t.tv_sec) < MIN_PLAUSIBLE_S) {
			warning("no reference time for gpsd: the system time is not set");
			return;
		}
		unsigned long long const ms = uint64_t(t.tv_sec)*1000 + uint64_t(t.tv_nsec)/1000000;

		char sentence[96];
		int const len = snprintf(sentence, sizeof(sentence),
		                         "$pglirm,ref_time,utc,%llu,unc_ms,%llu\r\n",
		                         ms, (unsigned long long)TIME_UNC_MS);

		if (!_ctrl_fifo.write(sentence, size_t(len)))
			error("the control pipe ", _ctrl, " is full");
	}

	/*
	 * The job on demand: clients report the channel 'gnss_request' (the
	 * ROM here) every 30 s while they need positions, any new content is a
	 * request. The job runs from the first request until 'idle_timeout_s'
	 * after the last one, as Android's GNSS HAL starts and stops it for its
	 * clients. The content found at the start is an old request: a client
	 * that still needs positions repeats it within 30 s.
	 *
	 * gpsd keeps time, position and orbits (gldata.sto) when its engine
	 * stops, about 15 s after its job stopped (WarmStandbyTimeout of the
	 * config). A start before the engine stopped is refused ("BRM already
	 * running"): a request within STOP_S after a stop starts the job
	 * STOP_S after the stop, by a timeout of its own.
	 */
	Attached_rom_dataspace _request { _env, "gnss_request" };

	Signal_handler<Main> _request_handler { _env.ep(), *this, &Main::_handle_request };

	enum { TICK_S = 10, STOP_S = 20, NMEA_TIMEOUT_S = 30 };

	bool     _running        = false;
	uint64_t _last_request_s = 0;
	bool     _requested      = false;   /* the clock starts at 0: a request at 0 counts */
	uint64_t _stop_ms        = 0;

	/* start of the job, for the time to the first fix in the log */
	uint64_t _job_start_s = 0;

	uint64_t _last_nmea_s = 0;

	/* the state of the job, logged every minute: it survives a disconnected log */
	unsigned _ticks       = 0;
	bool     _had_fix     = false;
	uint64_t _first_fix_s = 0;
	unsigned _max_used    = 0, _max_tracked = 0;

	void _start_job()
	{
		_running      = true;
		_job_start_s  = _now_s();
		_last_nmea_s  = _job_start_s;
		_time_pending = true;
		_had_fix      = false;
		_max_used     = _max_tracked = 0;
		_parser       = Nmea::Parser { };
		_logged_fix   = Nmea::Fix::NONE;
		_control("start_brm");
		_report();
	}

	void _stop_job()
	{
		_running = false;
		_stop_ms = _now_ms();
		_control("stop_brm");
		_log_state();
		_parser = Nmea::Parser { };
		_report();
	}

	/* a start is refused until the engine of the last job stopped */
	/* ms until a start is no longer refused, 0 if it may start now */
	uint64_t _start_delay_ms() const
	{
		uint64_t const since = _now_ms() - _stop_ms;
		return (!_stop_ms || since >= STOP_S*1000) ? 0 : STOP_S*1000 - since;
	}

	bool _wanted() const {
		return _requested && _now_s() - _last_request_s < _idle_timeout_s; }

	Timer::Connection _start_timer { _env };

	Signal_handler<Main> _start_handler { _env.ep(), *this, &Main::_handle_start };

	void _handle_start()
	{
		Libc::with_libc([&] {
			if (!_running && _wanted() && !_start_delay_ms())
				_start_job(); });
	}

	void _handle_request()
	{
		_request.update();
		_last_request_s = _now_s();
		_requested      = true;

		if (_running) return;

		uint64_t const delay_ms = _start_delay_ms();
		/* a margin for the rounding to ms */
		if (delay_ms)
			_start_timer.trigger_once((delay_ms + 10)*1000);
		else
			_start_job();
	}

	Timer::Connection _timer { _env };

	Signal_handler<Main> _tick_handler { _env.ep(), *this, &Main::_handle_tick };

	void _log_state()
	{
		Nmea::State const &s = _parser.state();
		if (_had_fix)
			log("state: fix ", Nmea::name(s.fix), ", first fix ", _first_fix_s,
			    " s after the start of the job, at most ", _max_used, " satellites used, ",
			    _max_tracked, " tracked");
		else
			log("state: fix ", Nmea::name(s.fix), ", no fix yet, at most ",
			    _max_tracked, " satellites tracked");
	}
	/*
	 * A tick of 10 s, a timer signal of the entrypoint: the stop after the
	 * last request, a start that waited for the engine to stop, and a new
	 * request of the job without NMEA for NMEA_TIMEOUT_S, e.g. after a
	 * start that gpsd refused or a restart of gpsd.
	 */
	void _handle_tick()
	{
		Libc::with_libc([&] {
			uint64_t const now = _now_s();
			bool const wanted = _wanted();

			if (!_running) {
				if (wanted && !_start_delay_ms()) _start_job();
				return;
			}
			if (!wanted) {
				log("no request for ", now - _last_request_s, " s");
				_stop_job();
				return;
			}
			if (++_ticks % 6 == 0) _log_state();

			if (now - _last_nmea_s >= NMEA_TIMEOUT_S) {
				log("no NMEA for ", now - _last_nmea_s, " s");
				_start_job();
			}
		});
	}

	Nmea::Fix _logged_fix = Nmea::Fix::NONE;

	void _report()
	{
		Nmea::State const &s = _parser.state();

		if (_running && s.fix != _logged_fix) {
			log("fix ", Nmea::name(s.fix), ", ", _now_s() - _job_start_s,
			    " s after the start of the job");
			_logged_fix = s.fix;
		}

		_reporter.generate([&] (Generator &g) {
			g.attribute("active", _running);
			g.attribute("fix", Nmea::name(s.fix));
			if (s.time_valid) {
				char t[32];
				snprintf(t, sizeof(t), "%04d-%02d-%02d %02d:%02d:%02d",
				         s.year, s.month, s.day, s.hour, s.minute, int(s.second));
				g.attribute("utc", Value(Cstring(t)));
			}
			if (s.fix != Nmea::Fix::NONE) {
				g.attribute("latitude",  _fmt("%.7f", s.latitude));
				g.attribute("longitude", _fmt("%.7f", s.longitude));
				if (s.fix == Nmea::Fix::FIX_3D) {
					g.attribute("altitude_m", _fmt("%.1f", s.altitude_m));
					if (s.geoid_separation_valid)
						g.attribute("geoid_separation_m", _fmt("%.1f", s.geoid_separation_m));
				}
				if (s.speed_valid)
					g.attribute("speed_mps", _fmt("%.2f", s.speed_mps));
				if (s.bearing_valid)
					g.attribute("bearing_deg", _fmt("%.1f", s.bearing_deg));
				g.attribute("hdop", _fmt("%.1f", s.hdop));
				g.attribute("pdop", _fmt("%.1f", s.pdop));
				g.attribute("vdop", _fmt("%.1f", s.vdop));
			}
			/* satellites, a satellite counts once over its signals */
			using Sat = Nmea::Satellite;
			unsigned const used    = s.satellites_with([] (Sat const &sat) { return sat.used; });
			unsigned const tracked = s.satellites_with([] (Sat const &sat) { return sat.cn0 > 0; });
			unsigned const visible = s.satellites_with([] (Sat const &)    { return true; });
			g.attribute("used",    used);
			g.attribute("tracked", tracked);

			_max_used    = max(_max_used, used);
			_max_tracked = max(_max_tracked, tracked);
			if (s.fix != Nmea::Fix::NONE && !_had_fix) {
				_had_fix     = true;
				_first_fix_s = _now_s() - _job_start_s;
			}
			g.attribute("visible", visible);

			for (unsigned i = 0; i < s.count; i++) {
				Nmea::Satellite const &sat = s.satellites[i];
				g.node("satellite", [&] {
					g.attribute("system", Nmea::name(sat.system));
					g.attribute("id", sat.id);
					if (sat.band[0])        g.attribute("band", Value(Cstring(sat.band)));
					if (sat.cn0 >= 0)       g.attribute("cn0", sat.cn0);
					if (sat.elevation >= 0) g.attribute("elevation", sat.elevation);
					if (sat.azimuth >= 0)   g.attribute("azimuth", sat.azimuth);
					if (sat.used)           g.attribute("used", "yes");
				});
			}
		});
	}

	/* one line, without CR/LF */
	void _line(char const *line)
	{
		_last_nmea_s = _now_s();
		if (_time_pending) {
			_time_pending = false;
			_inject_time();
		}
		if (_verbose) log(Cstring(line));
		if (_parser.feed(line)) _report();
	}

	char     _partial[256];
	unsigned _partial_len = 0;

	/*
	 * NMEA of gpsd, in lines; a reopen by gpsd needs nothing here, the
	 * fifo stays
	 */
	void _handle_nmea()
	{
		_nmea_fifo.drain([&] (char const *buf, size_t n) {
			for (size_t i = 0; i < n; i++) {
				char const c = buf[i];
				if (c == '\r' || c == '\n') {
					if (_partial_len) { _partial[_partial_len] = 0; _line(_partial); }
					_partial_len = 0;
				} else if (_partial_len < sizeof(_partial) - 1) {
					_partial[_partial_len++] = c;
				}
			}
		});
	}

	Main(Main const &) = delete;
	Main &operator = (Main const &) = delete;

	Main(Env &env) : _env(env)
	{
		if (!_ctrl_fifo.valid() || !_nmea_fifo.valid())
			error("invalid ring of the fifos ", _ctrl, " or ", _nmea);

		_request.sigh(_request_handler);

		_report();
		_handle_nmea();

		_timer.sigh(_tick_handler);
		_start_timer.sigh(_start_handler);
		_timer.trigger_periodic(TICK_S*1000*1000);
	}
};


void Libc::Component::construct(Libc::Env &env)
{
	Libc::with_libc([&] { static Gnss_nmea::Main main(env); });
}
