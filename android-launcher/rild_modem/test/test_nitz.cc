/*
 * \brief  Host test of the NITZ parser:
 *         c++ -I../src/include test_nitz.cc && ./a.out
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <rild_modem/nitz.h>
#include <stdio.h>

using namespace Rild_modem;

static unsigned failed;

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failed++; } } while (0)

static bool same(Nitz::Time const &t, unsigned y, unsigned mo, unsigned d,
                 unsigned h, unsigned mi, unsigned s)
{
	return t.year == y && t.month == mo && t.day == d
	    && t.hour == h && t.minute == mi && t.second == s;
}

int main()
{
	Nitz::Time t { };

	/* Switzerland in winter: UTC+1, no DST */
	CHECK(Nitz::parse("26/12/22,07:15:30+04,00", t));
	CHECK(same(t, 2026, 12, 22, 7, 15, 30));
	CHECK(t.zone_quarters == 4 && t.dst_hours == 0);

	/* negative zone of two digits, no DST field */
	CHECK(Nitz::parse("26/07/01,23:59:59-28", t));
	CHECK(t.zone_quarters == -28 && t.dst_hours == -1);

	/* malformed */
	CHECK(!Nitz::parse("", t));
	CHECK(!Nitz::parse("26/12/22 07:15:30+04", t));
	CHECK(!Nitz::parse("26/13/22,07:15:30+04", t));
	CHECK(!Nitz::parse("26/02/30,07:15:30+04", t));
	CHECK(!Nitz::parse("26/12/22,24:00:00+04", t));
	CHECK(!Nitz::parse("26/12/22,07:15:30+04,00x", t));

	/* moved on across a day, a month, a leap day and a year */
	CHECK(Nitz::parse("26/12/31,23:59:50+04,00", t));
	Nitz::add_seconds(t, 15);
	CHECK(same(t, 2027, 1, 1, 0, 0, 5));
	CHECK(Nitz::parse("28/02/28,23:00:00+00", t));
	Nitz::add_seconds(t, 3600);
	CHECK(same(t, 2028, 2, 29, 0, 0, 0));
	Nitz::add_seconds(t, 86400);
	CHECK(same(t, 2028, 3, 1, 0, 0, 0));

	/* the epoch round trip */
	unsigned y, m, d;
	Nitz::civil_from_days(Nitz::days_from_civil(2026, 12, 22), y, m, d);
	CHECK(y == 2026 && m == 12 && d == 22);
	CHECK(Nitz::days_from_civil(1970, 1, 1) == 0);

	if (failed) { printf("%u failed\n", failed); return 1; }
	printf("all passed\n");
	return 0;
}
