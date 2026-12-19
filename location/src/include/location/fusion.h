/*
 * \brief  The best position of the sources: GNSS, cells
 * \date   2026-12-19
 *
 * The GNSS fix while it is fresh. Else, of the last fix of each source,
 * the one with the smallest accuracy once aged: its accuracy plus the
 * distance the phone may have moved since, at the speed of the last GNSS
 * fix (a train's in a tunnel), at least 'min_speed_mps'. So a position
 * never jumps back to an older, worse one, and the accuracy grows while
 * nothing better comes. Fixes older than 'max_age_ms' are not used.
 *
 * The motion state of the phone (sensor_manager's channel 'motion_state':
 * its step count, heading, and whether it is still) moves the position of
 * an older fix by the steps since (dead reckoning of a walk), with
 * 'walk_error' of the distance walked as error. The direction of the walk
 * is the heading plus an offset learned from GNSS bearings while GNSS sees
 * the walk: in a pocket, the phone points anywhere. Without a consistent
 * offset or a heading, steps move nothing and add all of their distance
 * to the error. The time of
 * steps or of stillness does not age a fix; only the rest does, as in a
 * vehicle, and all of it without a motion state. After a GNSS fix faster
 * than 'walk_max_mps', all of it ages too: a smooth ride looks still and a
 * bumpy one makes steps. The speed of a GNSS fix ages others only while
 * the fix itself is younger than 'max_age_ms'. The step length is learned
 * from the GNSS speed while the phone walks with a fix.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _INCLUDE__LOCATION__FUSION_H_
#define _INCLUDE__LOCATION__FUSION_H_

#include <location/geo.h>
#include <stdint.h>

namespace Location {

	enum class Source { NONE, GNSS, CELL };

	inline char const *name(Source s)
	{
		switch (s) {
		case Source::GNSS: return "gnss";
		case Source::CELL: return "cell";
		case Source::NONE: break;
		}
		return "none";
	}

	/* the accuracy of a GNSS fix, which NMEA does not tell, from its HDOP */
	inline double gnss_accuracy_m(double hdop) {
		return hdop > 0 ? (5*hdop > 3 ? 5*hdop : 3) : 50; }

	/* the motion state at a time (monotonic) */
	struct Motion
	{
		uint64_t t_ms;
		uint64_t steps;         /* the step counter since the hub's start */
		double   heading_deg;   /* azimuth, clockwise from north */
		bool     still;
		bool     has_heading = true;   /* else steps only add to the error */
	};

	/* the dead-reckoned track since the start, at a time */
	struct Track
	{
		double east_m = 0, north_m = 0, walked_m = 0;
		double undirected_m = 0;   /* walked without a known direction */
		double aging_s = 0;        /* time not covered by steps or stillness */
	};

	struct Fix
	{
		Source   source     = Source::NONE;
		Position pos        { 0, 0 };
		double   accuracy_m = 0;
		uint64_t t_ms       = 0;    /* when it arrived, monotonic */

		bool   has_altitude = false, has_speed = false, has_bearing = false;
		double altitude_m   = 0,     speed_mps = 0,     bearing_deg = 0;
		bool   has_geoid_separation = false;
		double geoid_separation_m   = 0;   /* sea level above the ellipsoid */

		Track track { };    /* the track when it arrived, set by Fusion */

		bool valid() const { return source != Source::NONE; }
	};

	struct Fusion;
}


struct Location::Fusion
{
	struct Config
	{
		uint64_t fresh_ms      = 3000;
		uint64_t max_age_ms    = 600*1000;
		double   min_speed_mps = 2;
		double   walk_error    = 0.1;
		uint64_t motion_gap_ms = 5000;   /* a motion state is this long valid */
		double   walk_max_mps  = 3;      /* faster GNSS fixes are a vehicle's */

		/* the heading's offset is known after as many samples that agree */
		unsigned offset_samples     = 5;
		double   offset_consistency = 0.8;   /* length of their mean vector */
	};

	Config const cfg;

	Fix _gnss { }, _cell { };

	double   _speed_mps  = 0;   /* of the last GNSS fix with a speed */
	uint64_t _speed_t_ms = 0;

	/* the track up to '_track_ms' */
	Track    _track    { };
	uint64_t _track_ms = 0;
	bool     _motion   = false;   /* a motion state came */
	Motion   _last     { 0, 0, 0, false };
	bool     _aging    = true;    /* the last state neither walks nor stands */
	double   _step_m   = 0.7;

	/*
	 * The offset of the walking direction from the heading: the mean of
	 * its unit vectors, of all samples up to 'offset_samples', then a
	 * moving one
	 */
	double   _offset_x = 0, _offset_y = 0;
	unsigned _offset_n = 0;

	Fusion(Config const &cfg) : cfg(cfg) { }

	bool _offset_known() const
	{
		return _offset_n >= cfg.offset_samples
		    && hypot(_offset_x, _offset_y) >= cfg.offset_consistency;
	}

	void _offset_sample(double deg)
	{
		double const rad = deg*M_PI/180;
		_offset_n++;
		double const w = _offset_n < cfg.offset_samples ? 1.0/_offset_n
		                                                : 1.0/cfg.offset_samples;
		_offset_x += w*(cos(rad) - _offset_x);
		_offset_y += w*(sin(rad) - _offset_y);
	}

	bool _gnss_fresh_at(uint64_t t_ms) const
	{
		return _gnss.valid() && t_ms >= _gnss.t_ms && t_ms - _gnss.t_ms < cfg.fresh_ms;
	}

	double step_m() const { return _step_m; }

	/* the speed of the last GNSS fix with one, while that is not too old */
	double _speed_at(uint64_t now_ms) const
	{
		return now_ms - _speed_t_ms <= cfg.max_age_ms ? _speed_mps : 0;
	}

	bool _vehicle(uint64_t now_ms) const { return _speed_at(now_ms) > cfg.walk_max_mps; }

	/* the track at 'now_ms', the time since the last motion state included */
	Track _track_at(uint64_t now_ms) const
	{
		Track t = _track;
		uint64_t const dt = now_ms > _track_ms ? now_ms - _track_ms : 0;
		if (!_motion || _aging || dt > cfg.motion_gap_ms)
			t.aging_s += double(dt)/1000;
		return t;
	}

	void motion(Motion const &m)
	{
		uint64_t const dt      = m.t_ms > _track_ms ? m.t_ms - _track_ms : 0;
		uint64_t const steps   = _motion && m.steps > _last.steps ? m.steps - _last.steps : 0;
		bool     const gap     = !_motion || dt > cfg.motion_gap_ms;
		bool     const vehicle = _vehicle(m.t_ms);
		bool     const ages    = gap || vehicle || (!steps && !m.still);

		if (ages)
			_track.aging_s += double(dt)/1000;

		if (!gap && steps) {
			/* the step length while GNSS sees the walk */
			if (_gnss_fresh_at(m.t_ms) && _gnss.has_speed && dt) {
				double const sample = _gnss.speed_mps*double(dt)/1000/double(steps);
				if (sample > 0.3 && sample < 1.2)
					_step_m = 0.9*_step_m + 0.1*sample;
			}

			/* the heading's offset while GNSS sees the walk's direction */
			if (m.has_heading && _gnss_fresh_at(m.t_ms) && _gnss.has_bearing
			 && _gnss.has_speed && _gnss.speed_mps >= 0.5
			 && _gnss.speed_mps <= cfg.walk_max_mps)
				_offset_sample(_gnss.bearing_deg - m.heading_deg);

			double const d = double(steps)*_step_m;
			if (m.has_heading && _offset_known()) {
				double const rad = m.heading_deg*M_PI/180 + atan2(_offset_y, _offset_x);
				_track.east_m   += d*sin(rad);
				_track.north_m  += d*cos(rad);
				_track.walked_m += d;
			} else
				_track.undirected_m += d;
		}
		_aging    = !gap && ages;
		_track_ms = m.t_ms;
		_last     = m;
		_motion   = true;
	}

	void update(Fix f)
	{
		f.track = _track_at(f.t_ms);

		switch (f.source) {
		case Source::GNSS:
			_gnss = f;
			if (f.has_speed) { _speed_mps = f.speed_mps; _speed_t_ms = f.t_ms; }
			break;
		case Source::CELL: _cell = f; break;
		case Source::NONE: break;
		}
	}

	/* a source lost its position, e.g. no known cell in reach */
	void clear(Source s)
	{
		if (s == Source::CELL) _cell = Fix { };
		if (s == Source::GNSS) _gnss = Fix { };
	}

	/*
	 * The time a fix took over from the track when it arrived may not age
	 * the track later (a still state after it), so the differences are
	 * clamped: a fix never gets better than it came.
	 */
	double _aged_m(Fix const &f, Track const &now, uint64_t now_ms) const
	{
		auto since = [] (double now, double then) { return now > then ? now - then : 0; };

		double const v     = _speed_at(now_ms);
		double const speed = v > cfg.min_speed_mps ? v : cfg.min_speed_mps;
		return f.accuracy_m + speed*since(now.aging_s, f.track.aging_s)
		     + cfg.walk_error*since(now.walked_m, f.track.walked_m)
		     + since(now.undirected_m, f.track.undirected_m);
	}

	Fix best(uint64_t now_ms) const
	{
		if (_gnss.valid() && now_ms - _gnss.t_ms < cfg.fresh_ms)
			return _gnss;

		Track const now = _track_at(now_ms);

		Fix const *best = nullptr;
		Fix const *all[] { &_gnss, &_cell };
		for (Fix const *f : all) {
			if (!f->valid() || now_ms - f->t_ms > cfg.max_age_ms)
				continue;
			if (!best || _aged_m(*f, now, now_ms) < _aged_m(*best, now, now_ms))
				best = f;
		}
		if (!best)
			return Fix { };

		Fix result = *best;
		result.accuracy_m = _aged_m(*best, now, now_ms);
		result.pos = offset(best->pos, now.east_m  - best->track.east_m,
		                               now.north_m - best->track.north_m);
		return result;
	}
};

#endif /* _INCLUDE__LOCATION__FUSION_H_ */
