/*
 * \brief  rild_modem: network time (NITZ) of the radio HAL
 * \author Ivan Loskutov
 * \date   2026-12-22
 *
 * IRadioNetworkIndication.nitzTimeReceived carries the time of the network
 * as "yy/mm/dd,hh:mm:ss(+/-)tz[,dt]": the UTC time, the zone in quarter
 * hours, and the daylight-saving adjustment in hours, plus 'ageMs', how old
 * that time was when rild received it. 'parse' takes the string apart,
 * 'add_seconds' moves the time on by the age and the time since.
 *
 * Freestanding.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _INCLUDE__RILD_MODEM__NITZ_H_
#define _INCLUDE__RILD_MODEM__NITZ_H_

#include <stdint.h>

namespace Rild_modem { namespace Nitz {

	struct Time
	{
		unsigned year, month, day, hour, minute, second;   /* UTC */
		int      zone_quarters;                            /* local = UTC + zone */
		int      dst_hours;                                /* -1: not given */
	};

	/* days since 1970-01-01 of a date of the Gregorian calendar */
	inline int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
	{
		y -= m <= 2;
		int64_t  const era = (y >= 0 ? y : y - 399) / 400;
		unsigned const yoe = (unsigned)(y - era * 400);
		unsigned const doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
		unsigned const doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
		return era * 146097 + (int64_t)doe - 719468;
	}

	inline void civil_from_days(int64_t z, unsigned &y, unsigned &m, unsigned &d)
	{
		z += 719468;
		int64_t  const era = (z >= 0 ? z : z - 146096) / 146097;
		unsigned const doe = (unsigned)(z - era * 146097);
		unsigned const yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
		unsigned const doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
		unsigned const mp  = (5 * doy + 2) / 153;
		d = doy - (153 * mp + 2) / 5 + 1;
		m = mp < 10 ? mp + 3 : mp - 9;
		y = (unsigned)(yoe + era * 400 + (m <= 2));
	}

	inline unsigned days_in_month(unsigned y, unsigned m)
	{
		static unsigned const days[] { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
		bool const leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
		return (m == 2 && leap) ? 29 : days[m - 1];
	}

	/* a number of exactly 'digits' digits at 's', moved past it */
	inline bool number(char const *&s, unsigned digits, unsigned &v)
	{
		v = 0;
		for (unsigned i = 0; i < digits; i++, s++) {
			if (*s < '0' || *s > '9') return false;
			v = v * 10 + (unsigned)(*s - '0');
		}
		return true;
	}

	inline bool expect(char const *&s, char c)
	{
		if (*s != c) return false;
		s++;
		return true;
	}

	/* "yy/mm/dd,hh:mm:ss(+/-)tz[,dt]", years 00..99 are 2000..2099 */
	inline bool parse(char const *s, Time &t)
	{
		unsigned yy, tz;
		if (!number(s, 2, yy)       || !expect(s, '/')
		 || !number(s, 2, t.month)  || !expect(s, '/')
		 || !number(s, 2, t.day)    || !expect(s, ',')
		 || !number(s, 2, t.hour)   || !expect(s, ':')
		 || !number(s, 2, t.minute) || !expect(s, ':')
		 || !number(s, 2, t.second))
			return false;

		char const sign = *s++;
		if (sign != '+' && sign != '-') return false;

		/* the zone has one or two digits */
		if (!number(s, 1, tz)) return false;
		if (*s >= '0' && *s <= '9') tz = tz * 10 + (unsigned)(*s++ - '0');
		t.zone_quarters = sign == '-' ? -(int)tz : (int)tz;

		t.dst_hours = -1;
		if (*s == ',') {
			s++;
			unsigned dt;
			if (!number(s, 1, dt)) return false;
			if (*s >= '0' && *s <= '9') dt = dt * 10 + (unsigned)(*s++ - '0');
			t.dst_hours = (int)dt;
		}
		if (*s) return false;

		t.year = 2000 + yy;
		return t.month >= 1 && t.month <= 12
		    && t.day >= 1 && t.day <= days_in_month(t.year, t.month)
		    && t.hour <= 23 && t.minute <= 59 && t.second <= 59
		    && tz <= 56;
	}

	/* the UTC fields moved on by 'seconds' */
	inline void add_seconds(Time &t, uint64_t seconds)
	{
		int64_t const s = (days_from_civil(t.year, t.month, t.day) * 86400
		                + t.hour * 3600 + t.minute * 60 + t.second) + (int64_t)seconds;
		int64_t const days = s / 86400, rest = s % 86400;
		civil_from_days(days, t.year, t.month, t.day);
		t.hour   = (unsigned)(rest / 3600);
		t.minute = (unsigned)(rest / 60 % 60);
		t.second = (unsigned)(rest % 60);
	}
} }

#endif /* _INCLUDE__RILD_MODEM__NITZ_H_ */
