/*
 * \brief  Update policy of the GNSS assistance file
 * \date   2026-12-16
 *
 * When the next check of the file is due, the retries after a failed
 * check, the size of a plausible file, and the UTC times of the manifest
 * as text ("2026-12-16 22:31:00").
 *
 * Free of Genode, so that it builds on the host for tests.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _LTO_H_
#define _LTO_H_

#include <stdio.h>

namespace Lto {

	enum : long { DAY_S = 24*3600, RETRY_MIN_S = 30, RETRY_MAX_S = 15*60 };

	/* Broadcom's LTO files of 7 days are 140-180 KiB */
	enum : unsigned long { MIN_SIZE = 1024, MAX_SIZE = 1024*1024 };

	inline bool plausible_size(unsigned long n) { return n >= MIN_SIZE && n <= MAX_SIZE; }

	struct Check
	{
		bool file_valid;  /* the file is there, as the manifest describes it */
		bool same_url;    /* the manifest's URL is that of the config */
		long checked;     /* last successful check, UTC seconds, 0: never */

		/**
		 * Seconds until the next check, 0: now
		 *
		 * Once a day, at once for a missing or changed file, another URL,
		 * no check yet, or a check in the future (the clock went back).
		 */
		long due_in(long now) const
		{
			if (!file_valid || !same_url || checked <= 0 || checked > now)
				return 0;

			long const age = now - checked;
			return age >= DAY_S ? 0 : DAY_S - age;
		}
	};

	/* retries after a failed check, doubling from 30 s up to 15 min */
	struct Retry
	{
		long _s = RETRY_MIN_S;

		long next_s()
		{
			long const s = _s;
			_s = (_s*2 > RETRY_MAX_S) ? RETRY_MAX_S : _s*2;
			return s;
		}

		void reset() { _s = RETRY_MIN_S; }
	};

	namespace Utc {

		/* room for any year of a long, a date of this century takes 19 */
		enum { LEN = 48 };

		/* days since 1970-01-01 of a date, proleptic Gregorian calendar */
		inline long _days(long y, unsigned m, unsigned d)
		{
			y -= m <= 2;
			long     const era = (y >= 0 ? y : y - 399)/400;
			unsigned const yoe = unsigned(y - era*400);
			unsigned const doy = (153*(m > 2 ? m - 3 : m + 9) + 2)/5 + d - 1;
			unsigned const doe = yoe*365 + yoe/4 - yoe/100 + doy;
			return era*146097 + long(doe) - 719468;
		}

		inline void format(long t, char (&buf)[LEN])
		{
			long     const z   = (t >= 0 ? t : t - DAY_S + 1)/DAY_S + 719468;
			unsigned const sec = unsigned(t - (z - 719468)*DAY_S);

			long     const era = (z >= 0 ? z : z - 146096)/146097;
			unsigned const doe = unsigned(z - era*146097);
			unsigned const yoe = (doe - doe/1460 + doe/36524 - doe/146096)/365;
			unsigned const doy = doe - (365*yoe + yoe/4 - yoe/100);
			unsigned const mp  = (5*doy + 2)/153;
			unsigned const d   = doy - (153*mp + 2)/5 + 1;
			unsigned const m   = mp < 10 ? mp + 3 : mp - 9;
			long     const y   = long(yoe) + era*400 + (m <= 2);

			snprintf(buf, LEN, "%04ld-%02u-%02u %02u:%02u:%02u",
			         y, m, d, sec/3600, sec/60%60, sec%60);
		}

		/**
		 * Seconds of "YYYY-MM-DD hh:mm:ss", 0 for anything else
		 */
		inline long parse(char const *s)
		{
			if (!s) return 0;

			unsigned v[6] { };
			char const sep[6] { '-', '-', ' ', ':', ':', 0 };
			unsigned const digits[6] { 4, 2, 2, 2, 2, 2 };

			for (unsigned i = 0; i < 6; i++) {
				for (unsigned n = 0; n < digits[i]; n++, s++) {
					if (*s < '0' || *s > '9') return 0;
					v[i] = v[i]*10 + unsigned(*s - '0');
				}
				if (*s != sep[i]) return 0;
				if (sep[i]) s++;
			}

			unsigned const y = v[0], m = v[1], d = v[2];
			if (m < 1 || m > 12 || d < 1 || d > 31 || v[3] > 23 || v[4] > 59 || v[5] > 59)
				return 0;

			return _days(y, m, d)*DAY_S + v[3]*3600 + v[4]*60 + v[5];
		}
	}
}

#endif /* _LTO_H_ */
