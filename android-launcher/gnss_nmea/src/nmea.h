/*
 * \brief  GNSS state from NMEA 0183 (4.1) sentences
 * \date   2026-12-14
 *
 * 'Parser::feed' takes one sentence ("$GPGGA,...*4F") at a time. Sentences
 * of one epoch collect in the pending state, an RMC ends the epoch: its
 * return value tells that 'state()' is new. GGA gives position and height,
 * RMC time, speed, and bearing, GSA the dilutions and the satellites of
 * the fix, GSV the satellites in view per system and signal.
 *
 * Free of Genode, so that it builds on the host for tests.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _NMEA_H_
#define _NMEA_H_

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace Nmea {

	enum class System { UNKNOWN, GPS, GLONASS, GALILEO, BEIDOU, QZSS, NAVIC, SBAS };
	enum class Fix    { NONE, FIX_2D, FIX_3D };

	inline char const *name(System s)
	{
		switch (s) {
		case System::GPS:     return "GPS";
		case System::GLONASS: return "GLONASS";
		case System::GALILEO: return "Galileo";
		case System::BEIDOU:  return "BeiDou";
		case System::QZSS:    return "QZSS";
		case System::NAVIC:   return "NavIC";
		case System::SBAS:    return "SBAS";
		case System::UNKNOWN: break;
		}
		return "unknown";
	}

	inline char const *name(Fix f)
	{
		switch (f) {
		case Fix::FIX_2D: return "2d";
		case Fix::FIX_3D: return "3d";
		case Fix::NONE:   break;
		}
		return "none";
	}

	struct Satellite
	{
		System   system;
		unsigned id;          /* number within its system, e.g. BeiDou C30 is 30 */
		char     band[4];     /* "L1", "L5", "E1", "E5a", "B1", ... or "" */
		int      cn0;         /* dB-Hz, -1 not tracked */
		int      elevation;   /* degrees, -1 unknown */
		int      azimuth;     /* degrees, -1 unknown */
		bool     used;
	};

	struct State
	{
		enum { MAX_SATELLITES = 128 };

		Fix    fix = Fix::NONE;
		bool   time_valid = false;
		int    year = 0, month = 0, day = 0, hour = 0, minute = 0;
		double second = 0;

		double latitude = 0, longitude = 0, altitude_m = 0;   /* above sea level */
		double geoid_separation_m = 0;   /* sea level above the WGS84 ellipsoid */
		bool   geoid_separation_valid = false;
		double speed_mps = 0, bearing_deg = 0;
		bool   speed_valid = false, bearing_valid = false;
		double hdop = 0, pdop = 0, vdop = 0;
		unsigned used = 0;

		Satellite satellites[MAX_SATELLITES] { };
		unsigned  count = 0;   /* entries: one per satellite and signal */

		/**
		 * The number of satellites, not of their signals, of which
		 * 'selected' takes at least one entry
		 */
		template <typename FN>
		unsigned satellites_with(FN const &selected) const
		{
			unsigned n = 0;
			for (unsigned i = 0; i < count; i++) {
				Satellite const &s = satellites[i];
				if (!selected(s)) continue;
				bool seen = false;
				for (unsigned j = 0; j < i && !seen; j++)
					seen = satellites[j].system == s.system && satellites[j].id == s.id
					    && selected(satellites[j]);
				if (!seen) n++;
			}
			return n;
		}
	};

	class Parser;
}


class Nmea::Parser
{
	private:

		enum { MAX_FIELDS = 24, MAX_USED = 16, MAX_LISTS = 16, LIST_SIZE = 64,
		       STALE_EPOCHS = 3 };

		struct Field { char const *s; unsigned len; };

		/*
		 * Satellites in view of one talker and signal, from a GSV cycle
		 *
		 * The sentences of a cycle are numbered per talker: one cycle may
		 * hold several signals (gpsd of the Pixel 7 sends E1 and E5a of
		 * Galileo in one), so the first sentence starts and the last one
		 * ends the lists of all signals of the talker.
		 */
		struct List
		{
			bool      valid = false;
			bool      in_cycle = false;   /* has sentences of the current cycle */
			char      talker[3] { };
			unsigned  signal = 0;
			unsigned  epoch = 0;       /* epoch of the last complete cycle */
			Satellite sats[LIST_SIZE] { };
			unsigned  count = 0;
			Satellite pending[LIST_SIZE] { };
			unsigned  pending_count = 0;
		};

		/*
		 * The satellites of the fix of one system and signal, from the GSA
		 * of this epoch; ANY: of all signals (NMEA 4.11 'GN' talker)
		 */
		enum : unsigned { ANY = ~0u };
		struct Used { System system; unsigned signal; unsigned ids[MAX_USED * 4]; unsigned count; };

		State    _state   { };   /* last complete epoch */
		State    _pending { };   /* fix data of the current epoch */
		List     _lists[MAX_LISTS] { };
		Used     _used[MAX_LISTS] { };
		unsigned _used_count = 0;
		unsigned _epoch = 0;

		static bool _empty(Field const &f) { return f.len == 0; }

		static double _num(Field const &f)
		{
			char buf[32];
			unsigned const n = f.len < sizeof(buf) - 1 ? f.len : sizeof(buf) - 1;
			memcpy(buf, f.s, n); buf[n] = 0;
			return strtod(buf, nullptr);
		}

		static long _int(Field const &f, int base = 10)
		{
			char buf[16];
			unsigned const n = f.len < sizeof(buf) - 1 ? f.len : sizeof(buf) - 1;
			memcpy(buf, f.s, n); buf[n] = 0;
			return strtol(buf, nullptr, base);
		}

		/* ddmm.mmmm with hemisphere */
		static double _degrees(Field const &v, Field const &hemi)
		{
			double const raw = _num(v);
			double const deg = floor(raw / 100) + fmod(raw, 100) / 60;
			return (hemi.len && (hemi.s[0] == 'S' || hemi.s[0] == 'W')) ? -deg : deg;
		}

		static System _system_of_talker(char const *t)
		{
			if (!strncmp(t, "GP", 2)) return System::GPS;
			if (!strncmp(t, "GL", 2)) return System::GLONASS;
			if (!strncmp(t, "GA", 2)) return System::GALILEO;
			if (!strncmp(t, "GB", 2) || !strncmp(t, "BD", 2)) return System::BEIDOU;
			if (!strncmp(t, "GQ", 2) || !strncmp(t, "QZ", 2)) return System::QZSS;
			if (!strncmp(t, "GI", 2) || !strncmp(t, "NC", 2)) return System::NAVIC;
			return System::UNKNOWN;
		}

		/* system ID of GSA/GSV (NMEA 4.1) */
		static System _system_of_id(long id)
		{
			switch (id) {
			case 1: return System::GPS;
			case 2: return System::GLONASS;
			case 3: return System::GALILEO;
			case 4: return System::BEIDOU;
			case 5: return System::QZSS;
			case 6: return System::NAVIC;
			}
			return System::UNKNOWN;
		}

		/* numbering of the "GN" talker without system ID (NMEA 2.3 ranges) */
		static System _system_of_prn(unsigned prn)
		{
			if (prn >=   1 && prn <=  32) return System::GPS;
			if (prn >=  33 && prn <=  64) return System::SBAS;
			if (prn >=  65 && prn <=  96) return System::GLONASS;
			if (prn >= 193 && prn <= 200) return System::QZSS;
			if (prn >= 201 && prn <= 263) return System::BEIDOU;
			if (prn >= 301 && prn <= 336) return System::GALILEO;
			return System::UNKNOWN;
		}

		/* number within its system of a satellite in the ranges above */
		static unsigned _number_in_system(System sys, unsigned prn)
		{
			if (sys == System::BEIDOU  && prn > 200) return prn - 200;
			if (sys == System::GALILEO && prn > 300) return prn - 300;
			if (sys == System::GALILEO && prn > 100) return prn - 100;   /* gpsd */
			return prn;
		}

		/*
		 * The signal of a GSA or GSV without a signal ID: the primary one
		 * of the system (NMEA 4.11), as $PSSGR,GSA of gpsd names it
		 */
		static unsigned _primary_signal(System s)
		{
			return s == System::GALILEO ? 7 : 1;
		}

		/* band of the signal ID of GSV (NMEA 4.11) */
		static char const *_band(System s, unsigned sig)
		{
			switch (s) {
			case System::GPS:
				if (sig >= 1 && sig <= 3) return "L1";
				if (sig >= 4 && sig <= 6) return "L2";
				if (sig == 7 || sig == 8) return "L5";
				break;
			case System::QZSS:
				if (sig >= 1 && sig <= 4) return "L1";
				if (sig == 5 || sig == 6) return "L2";
				if (sig == 7 || sig == 8) return "L5";
				if (sig == 9 || sig == 10) return "L6";
				break;
			case System::GLONASS:
				if (sig == 1 || sig == 2) return "G1";
				if (sig == 3 || sig == 4) return "G2";
				break;
			case System::GALILEO:
				if (sig == 1) return "E5a";
				if (sig == 2) return "E5b";
				if (sig == 3) return "E5";
				if (sig == 4 || sig == 5) return "E6";
				if (sig == 6 || sig == 7) return "E1";
				break;
			case System::BEIDOU:
				if (sig >= 1 && sig <= 4) return "B1";
				if (sig == 5) return "B2a";
				if (sig == 6) return "B2b";
				if (sig == 7 || sig == 11 || sig == 12) return "B2";
				if (sig >= 8 && sig <= 10) return "B3";
				break;
			case System::NAVIC:
				return "L5";
			default: break;
			}
			return "";
		}

		Used *_used_of(System s, unsigned signal)
		{
			for (unsigned i = 0; i < _used_count; i++)
				if (_used[i].system == s && _used[i].signal == signal)
					return &_used[i];
			if (_used_count == MAX_LISTS) return nullptr;
			Used &u = _used[_used_count++];
			u = Used { s, signal, { }, 0 };
			return &u;
		}

		bool _is_used(System s, unsigned signal, unsigned id) const
		{
			for (unsigned i = 0; i < _used_count; i++) {
				Used const &u = _used[i];
				if (u.system != s || (u.signal != ANY && u.signal != signal)) continue;
				for (unsigned j = 0; j < u.count; j++)
					if (u.ids[j] == id) return true;
			}
			return false;
		}

		List *_list(char const *talker, unsigned signal)
		{
			List *free_list = nullptr;
			for (List &l : _lists) {
				if (l.valid && !strncmp(l.talker, talker, 2) && l.signal == signal)
					return &l;
				if (!l.valid && !free_list) free_list = &l;
			}
			if (!free_list) return nullptr;
			*free_list = List { };
			free_list->valid = true;
			memcpy(free_list->talker, talker, 2);
			free_list->signal = signal;
			return free_list;
		}

		void _time(Field const &hhmmss)
		{
			if (hhmmss.len < 6) return;
			char const *s = hhmmss.s;
			_pending.hour   = (s[0]-'0')*10 + (s[1]-'0');
			_pending.minute = (s[2]-'0')*10 + (s[3]-'0');
			_pending.second = _num({ s + 4, hhmmss.len - 4 });
		}

		void _gga(Field const *f, unsigned n)
		{
			if (n < 10) return;
			_time(f[1]);
			long const quality = _int(f[6]);
			if (quality > 0 && !_empty(f[2]) && !_empty(f[4])) {
				_pending.latitude  = _degrees(f[2], f[3]);
				_pending.longitude = _degrees(f[4], f[5]);
				if (!_empty(f[9])) _pending.altitude_m = _num(f[9]);
				_pending.geoid_separation_valid = n > 11 && !_empty(f[11]);
				if (_pending.geoid_separation_valid)
					_pending.geoid_separation_m = _num(f[11]);
			}
			_pending.used = unsigned(_int(f[7]));
			if (!_empty(f[8])) _pending.hdop = _num(f[8]);
			if (quality == 0) _pending.fix = Fix::NONE;
			else if (_pending.fix == Fix::NONE) _pending.fix = Fix::FIX_3D;
		}

		/*
		 * GSA of a system's talker (gpsd: GP, GL, GA, BD, QZ, NC): its last
		 * field is the signal. Of the talker 'GN' (NMEA 4.11), the system,
		 * for all its signals.
		 */
		void _gsa(char const *talker, Field const *f, unsigned n)
		{
			if (n < 18) return;
			bool const last = n >= 19 && !_empty(f[18]);

			System const talker_sys = _system_of_talker(talker);
			if (talker_sys != System::UNKNOWN)
				_gsa_of(f, talker_sys, last ? unsigned(_int(f[18], 16))
				                               : _primary_signal(talker_sys));
			else
				_gsa_of(f, last ? _system_of_id(_int(f[18], 16)) : System::UNKNOWN, ANY);
		}

		/* $PSSGR,GSA of gpsd: a GSA with system and signal ID */
		void _pssgr_gsa(Field const *f, unsigned n)
		{
			if (n < 20) return;
			System const sys = _system_of_id(_int(f[18], 16));
			if (sys != System::UNKNOWN)
				_gsa_of(f, sys, unsigned(_int(f[19], 16)));
		}

		void _gsa_of(Field const *f, System sys, unsigned signal)
		{
			long const mode = _int(f[2]);
			_pending.fix = mode == 3 ? Fix::FIX_3D : mode == 2 ? Fix::FIX_2D : Fix::NONE;

			for (unsigned i = 3; i < 15; i++) {
				if (_empty(f[i])) continue;
				unsigned const id = unsigned(_int(f[i]));
				System const s = sys != System::UNKNOWN ? sys : _system_of_prn(id);
				unsigned const nr = _number_in_system(s, id);
				if (_is_used(s, signal, nr)) continue;
				Used *u = _used_of(s, signal);
				if (u && u->count < sizeof(u->ids)/sizeof(u->ids[0]))
					u->ids[u->count++] = nr;
			}
			if (!_empty(f[15])) _pending.pdop = _num(f[15]);
			if (!_empty(f[16])) _pending.hdop = _num(f[16]);
			if (!_empty(f[17])) _pending.vdop = _num(f[17]);
		}

		void _gsv(char const *talker, Field const *f, unsigned n)
		{
			if (n < 4) return;
			unsigned const total = unsigned(_int(f[1]));
			unsigned const index = unsigned(_int(f[2]));

			/* 4 satellites of 4 fields, an optional signal ID behind them */
			System   const talker_sys = _system_of_talker(talker);
			unsigned const sat_fields = n - 4;
			unsigned const signal = (sat_fields % 4 == 1) ? unsigned(_int(f[n-1], 16))
			                      : talker_sys != System::UNKNOWN ? _primary_signal(talker_sys) : 0;

			auto for_each_list_of_talker = [&] (auto const &fn) {
				for (List &o : _lists)
					if (o.valid && !strncmp(o.talker, talker, 2)) fn(o); };

			if (index == 1)
				for_each_list_of_talker([&] (List &o) {
					o.pending_count = 0;
					o.in_cycle      = false; });

			List *l = _list(talker, signal);
			if (!l) return;
			l->in_cycle = true;

			for (unsigned i = 4; i + 3 < n && l->pending_count < LIST_SIZE; i += 4) {
				if (_empty(f[i])) continue;
				Satellite &s = l->pending[l->pending_count++];
				unsigned const prn = unsigned(_int(f[i]));
				s.system    = talker_sys != System::UNKNOWN ? talker_sys : _system_of_prn(prn);
				s.id        = _number_in_system(s.system, prn);
				s.elevation = _empty(f[i+1]) ? -1 : int(_int(f[i+1]));
				s.azimuth   = _empty(f[i+2]) ? -1 : int(_int(f[i+2]));
				s.cn0       = _empty(f[i+3]) ? -1 : int(_int(f[i+3]));
				snprintf(s.band, sizeof(s.band), "%s", _band(s.system, signal));
				s.used = false;
			}
			if (index == total)
				for_each_list_of_talker([&] (List &o) {
					if (!o.in_cycle) return;
					memcpy(o.sats, o.pending, sizeof(o.sats));
					o.count    = o.pending_count;
					o.epoch    = _epoch;
					o.in_cycle = false; });
		}

		void _rmc(Field const *f, unsigned n)
		{
			if (n < 10) return;
			_time(f[1]);
			bool const valid = f[2].len && f[2].s[0] == 'A';
			if (valid && !_empty(f[3]) && !_empty(f[5])) {
				_pending.latitude  = _degrees(f[3], f[4]);
				_pending.longitude = _degrees(f[5], f[6]);
			}
			_pending.speed_valid   = valid && !_empty(f[7]);
			_pending.bearing_valid = valid && !_empty(f[8]);
			if (_pending.speed_valid)   _pending.speed_mps   = _num(f[7]) * 0.514444;
			if (_pending.bearing_valid) _pending.bearing_deg = _num(f[8]);
			if (f[9].len >= 6 && !_empty(f[1])) {
				char const *d = f[9].s;
				_pending.day   = (d[0]-'0')*10 + (d[1]-'0');
				_pending.month = (d[2]-'0')*10 + (d[3]-'0');
				_pending.year  = 2000 + (d[4]-'0')*10 + (d[5]-'0');
				_pending.time_valid = true;
			}
			if (!valid) _pending.fix = Fix::NONE;
		}

		/* the RMC ends the epoch: the pending state becomes the state */
		void _commit()
		{
			_pending.count = 0;
			for (List &l : _lists) {
				if (!l.valid) continue;
				if (_epoch - l.epoch > STALE_EPOCHS) { l.valid = false; continue; }
				for (unsigned i = 0; i < l.count && _pending.count < State::MAX_SATELLITES; i++) {
					Satellite s = l.sats[i];
					s.used = s.cn0 > 0 && _is_used(s.system, l.signal, s.id);
					_pending.satellites[_pending.count++] = s;
				}
			}
			_state = _pending;

			/* fix data stays until the next epoch overwrites it */
			_used_count = 0;
			_epoch++;
		}

		static bool _checksum_ok(char const *line, char const *star)
		{
			if (!star || star[1] == 0 || star[2] == 0) return true;   /* none */
			unsigned c = 0;
			for (char const *p = line + 1; p < star; p++) c ^= (unsigned char)*p;
			char hex[3] = { star[1], star[2], 0 };
			return c == unsigned(strtoul(hex, nullptr, 16));
		}

	public:

		/**
		 * Take one sentence, true if it completed an epoch
		 */
		bool feed(char const *line)
		{
			if (line[0] != '$' || strlen(line) < 7) return false;

			char const *star = strchr(line, '*');
			if (!_checksum_ok(line, star)) return false;

			unsigned const end = star ? unsigned(star - line) : unsigned(strcspn(line, "\r\n"));

			Field f[MAX_FIELDS] { };
			unsigned n = 0;
			unsigned start = 1;
			for (unsigned i = 1; i <= end && n < MAX_FIELDS; i++) {
				if (i == end || line[i] == ',') {
					f[n++] = { line + start, i - start };
					start = i + 1;
				}
			}
			if (n == 0 || f[0].len != 5) return false;

			char const talker[3] = { f[0].s[0], f[0].s[1], 0 };
			char const *type = f[0].s + 2;

			if (!strncmp(f[0].s, "PSSGR", 5)) {
				if (n > 1 && f[1].len == 3 && !strncmp(f[1].s, "GSA", 3))
					_pssgr_gsa(f + 1, n - 1);
				return false;
			}

			if      (!strncmp(type, "GGA", 3)) _gga(f, n);
			else if (!strncmp(type, "GSA", 3)) _gsa(talker, f, n);
			else if (!strncmp(type, "GSV", 3)) _gsv(talker, f, n);
			else if (!strncmp(type, "RMC", 3)) { _rmc(f, n); _commit(); return true; }
			return false;
		}

		State const &state() const { return _state; }
};

#endif /* _NMEA_H_ */
