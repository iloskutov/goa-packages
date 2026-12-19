/*
 * \brief  A position from the known positions of transmitters in reach
 * \date   2026-12-19
 *
 * The transmitters are the cells of the modem whose positions the
 * database knows. One transmitter: its
 * position, its range as the accuracy. Several: their mean, weighted by
 * the signal, and as accuracy the larger of the smallest range and the
 * weighted spread around the mean.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _INCLUDE__LOCATION__ESTIMATE_H_
#define _INCLUDE__LOCATION__ESTIMATE_H_

#include <location/geo.h>

namespace Location {

	struct Transmitter
	{
		Position pos;
		double   range_m;
		double   weight;   /* > 0, larger for a stronger signal */
	};

	struct Estimate
	{
		bool     valid;
		Position pos;
		double   accuracy_m;
		unsigned count;
	};

	/* weight of a signal in dBm: its amplitude relative to 1 mW */
	inline double weight_of_dbm(int dbm) { return pow(10.0, dbm/20.0); }

	inline Estimate estimate(Transmitter const *t, unsigned n)
	{
		double w_sum = 0, lat = 0, lon = 0, range = 0;
		for (unsigned i = 0; i < n; i++) {
			w_sum += t[i].weight;
			lat   += t[i].weight*t[i].pos.latitude;
			lon   += t[i].weight*t[i].pos.longitude;
			if (i == 0 || t[i].range_m < range)
				range = t[i].range_m;
		}
		if (!n || w_sum <= 0)
			return { false, { 0, 0 }, 0, 0 };

		Position const mean { lat/w_sum, lon/w_sum };

		double spread = 0;
		for (unsigned i = 0; i < n; i++) {
			double const d = distance_m(mean, t[i].pos);
			spread += t[i].weight*d*d;
		}
		spread = sqrt(spread/w_sum);

		return { true, mean, spread > range ? spread : range, n };
	}
}

#endif /* _INCLUDE__LOCATION__ESTIMATE_H_ */
