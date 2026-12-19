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
	};

	Config const cfg;

	Fix _gnss { }, _cell { };

	double _speed_mps = 0;   /* of the last GNSS fix with a speed */

	Fusion(Config const &cfg) : cfg(cfg) { }

	void update(Fix const &f)
	{
		switch (f.source) {
		case Source::GNSS:
			_gnss = f;
			if (f.has_speed) _speed_mps = f.speed_mps;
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

	double _aged_m(Fix const &f, uint64_t now_ms) const
	{
		double const speed = _speed_mps > cfg.min_speed_mps ? _speed_mps : cfg.min_speed_mps;
		return f.accuracy_m + speed*double(now_ms - f.t_ms)/1000;
	}

	Fix best(uint64_t now_ms) const
	{
		if (_gnss.valid() && now_ms - _gnss.t_ms < cfg.fresh_ms)
			return _gnss;

		Fix const *best = nullptr;
		Fix const *all[] { &_gnss, &_cell };
		for (Fix const *f : all) {
			if (!f->valid() || now_ms - f->t_ms > cfg.max_age_ms)
				continue;
			if (!best || _aged_m(*f, now_ms) < _aged_m(*best, now_ms))
				best = f;
		}
		if (!best)
			return Fix { };

		Fix result = *best;
		result.accuracy_m = _aged_m(*best, now_ms);
		return result;
	}
};

#endif /* _INCLUDE__LOCATION__FUSION_H_ */
