/*
 * \brief  Positions on the earth and their distance
 * \date   2026-12-19
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _INCLUDE__LOCATION__GEO_H_
#define _INCLUDE__LOCATION__GEO_H_

#include <math.h>

namespace Location {

	struct Position
	{
		double latitude, longitude;   /* degrees */
	};

	/*
	 * Distance in m, equirectangular: exact enough over the few km
	 * between the cells or access points of one estimate
	 */
	inline double distance_m(Position a, Position b)
	{
		double const R   = 6371000.0;
		double const rad = M_PI/180;
		double const x   = (b.longitude - a.longitude)*rad
		                 * cos((a.latitude + b.latitude)/2*rad);
		double const y   = (b.latitude - a.latitude)*rad;
		return R*sqrt(x*x + y*y);
	}

	/* the position 'east_m' and 'north_m' away, equirectangular */
	inline Position offset(Position p, double east_m, double north_m)
	{
		double const R   = 6371000.0;
		double const rad = M_PI/180;
		return { p.latitude  + north_m/R/rad,
		         p.longitude + east_m/(R*cos(p.latitude*rad))/rad };
	}
}

#endif /* _INCLUDE__LOCATION__GEO_H_ */
