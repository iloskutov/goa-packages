/*
 * \brief  Cells learned from the GNSS fixes taken while they served
 * \date   2026-12-21
 *
 * A cell that OpenCellID does not know gets its position from the fixes
 * of the phone itself: the mean of the fixes while the cell served and
 * their spread (from their bounding box), as OpenCellID aggregates the
 * measurements of its users.
 * One fix says little about the size of a cell, so the range of a
 * learned cell is at least 'MIN_RANGE_M'.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _INCLUDE__LOCATION__LEARNING_H_
#define _INCLUDE__LOCATION__LEARNING_H_

#include <location/geo.h>

namespace Location {

	struct Learned_cell
	{
		Position mean;
		Position south_west, north_east;   /* bounding box of the fixes */
		unsigned samples;

		/* bound of the distance of a fix from the mean: the farthest corner */
		double spread_m() const
		{
			Position const corners[] {
				south_west, north_east,
				{ south_west.latitude, north_east.longitude },
				{ north_east.latitude, south_west.longitude } };
			double d = 0;
			for (Position const &p : corners)
				if (distance_m(mean, p) > d) d = distance_m(mean, p);
			return d;
		}
	};

	namespace Learning {

		static constexpr double   MAX_FIX_ACCURACY_M = 50;
		static constexpr unsigned MIN_INTERVAL_MS    = 30*1000;
		static constexpr double   MIN_RANGE_M        = 500;

		/* whether a fix of this accuracy teaches the serving cell */
		inline bool fix_usable(double accuracy_m) {
			return accuracy_m > 0 && accuracy_m <= MAX_FIX_ACCURACY_M; }

		/* the cell with one more fix */
		inline Learned_cell with_fix(Learned_cell c, Position fix)
		{
			if (!c.samples)
				return { fix, fix, fix, 1 };

			unsigned const n = c.samples + 1;
			auto min = [] (double a, double b) { return a < b ? a : b; };
			auto max = [] (double a, double b) { return a > b ? a : b; };
			return {
				{ c.mean.latitude  + (fix.latitude  - c.mean.latitude )/n,
				  c.mean.longitude + (fix.longitude - c.mean.longitude)/n },
				{ min(c.south_west.latitude, fix.latitude), min(c.south_west.longitude, fix.longitude) },
				{ max(c.north_east.latitude, fix.latitude), max(c.north_east.longitude, fix.longitude) },
				n };
		}

		inline double range_m(Learned_cell const &c) {
			return c.spread_m() > MIN_RANGE_M ? c.spread_m() : MIN_RANGE_M; }
	}
}

#endif /* _INCLUDE__LOCATION__LEARNING_H_ */
