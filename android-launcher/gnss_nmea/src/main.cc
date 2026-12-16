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

	/* 0: the job runs until gpsd ends */
	unsigned const _save_interval_s =
		_config.node().attribute_value("save_interval_s", 0U);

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

	/* start of the job, for the time to the first fix in the log */
	uint64_t _job_start_s = 0;

	void _start_job()
	{
		_job_start_s  = _now_s();
		_time_pending = true;
		_control("start_brm");
	}

	uint64_t _last_nmea_s = _now_s();

	/*
	 * A tick of 10 s, a timer signal of the entrypoint.
	 *
	 * gpsd keeps time, position and orbits (gldata.sto) when its engine
	 * stops, about 15 s after its job stopped (WarmStandbyTimeout of the
	 * config). Every 'save_interval_s', the job is stopped and started anew
	 * after STOP_S: a start before the engine stopped is refused ("BRM
	 * already running"). Without NMEA for NMEA_TIMEOUT_S, e.g. after a start
	 * that gpsd refused or a restart of gpsd, the job is requested again.
	 */
	enum { TICK_S = 10, STOP_S = 20, NMEA_TIMEOUT_S = 30 };

	Timer::Connection _timer { _env };

	Signal_handler<Main> _tick_handler { _env.ep(), *this, &Main::_handle_tick };

	bool     _stopping = false;
	uint64_t _stop_s   = 0;

	/* the state, logged every minute: it survives a disconnected log */
	unsigned _ticks       = 0;
	bool     _had_fix     = false;
	uint64_t _first_fix_s = 0;
	unsigned _max_used    = 0, _max_tracked = 0;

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
	uint64_t _save_s   = _now_s() + _save_interval_s;

	void _handle_tick()
	{
		Libc::with_libc([&] {
			uint64_t const now = _now_s();

			if (++_ticks % 6 == 0) _log_state();

			if (_stopping) {
				if (now - _stop_s < STOP_S) return;
				_start_job();
				_stopping    = false;
				_last_nmea_s = now;
				_save_s      = now + _save_interval_s;
				return;
			}
			if (_save_interval_s && now >= _save_s) {
				_control("stop_brm");
				_stopping = true;
				_stop_s   = now;
				return;
			}
			if (now - _last_nmea_s >= NMEA_TIMEOUT_S) {
				log("no NMEA for ", now - _last_nmea_s, " s");
				_start_job();
				_last_nmea_s = now;
			}
		});
	}

	Nmea::Fix _logged_fix = Nmea::Fix::NONE;

	void _report()
	{
		Nmea::State const &s = _parser.state();

		if (s.fix != _logged_fix) {
			log("fix ", Nmea::name(s.fix), ", ", _now_s() - _job_start_s,
			    " s after the start of the job");
			_logged_fix = s.fix;
		}

		_reporter.generate([&] (Generator &g) {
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

		_report();
		_start_job();
		_handle_nmea();

		_timer.sigh(_tick_handler);
		_timer.trigger_periodic(TICK_S*1000*1000);
	}
};


void Libc::Component::construct(Libc::Env &env)
{
	Libc::with_libc([&] { static Gnss_nmea::Main main(env); });
}
