/*
 * \brief  Host test of the NMEA parser: c++ -I../src test_nmea.cc && ./a.out
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <nmea.h>
#include <stdio.h>

static unsigned failed;

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failed++; } } while (0)

static bool near(double a, double b) { return fabs(a - b) < 1e-6; }

int main()
{
	/* an epoch with a 3D fix: GPS on L1 and L5, Galileo, NMEA 4.11 IDs */
	char const *epoch[] = {
		"$GNGGA,123519.00,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*77",
		"$GNGSA,A,3,04,05,09,12,,,,,,,,,2.5,1.3,2.1,1*3C",
		"$GNGSA,A,3,11,26,,,,,,,,,,,2.5,1.3,2.1,3*31",
		"$GPGSV,2,1,05,04,40,083,46,05,17,308,41,09,07,344,39,12,77,168,47,1*6E",
		"$GPGSV,2,2,05,25,10,050,,1*52",
		"$GPGSV,1,1,02,04,40,083,38,09,07,344,30,8*61",
		"$GAGSV,1,1,02,11,30,120,35,26,55,210,42,7*76",
		"$GNRMC,123519.00,A,4807.038,N,01131.000,E,10.0,084.4,141226,,,A*74",
	};

	Nmea::Parser p;
	unsigned completed = 0;
	for (char const *l : epoch)
		if (p.feed(l)) completed++;

	Nmea::State const &s = p.state();
	CHECK(completed == 1);
	CHECK(s.fix == Nmea::Fix::FIX_3D);
	CHECK(near(s.latitude,  48 + 7.038/60));
	CHECK(near(s.longitude, 11 + 31.0/60));
	CHECK(near(s.altitude_m, 545.4));
	CHECK(s.geoid_separation_valid && near(s.geoid_separation_m, 46.9));
	CHECK(s.used == 8);
	CHECK(near(s.hdop, 1.3) && near(s.pdop, 2.5) && near(s.vdop, 2.1));
	CHECK(s.time_valid && s.year == 2026 && s.month == 12 && s.day == 14);
	CHECK(s.hour == 12 && s.minute == 35 && near(s.second, 19));
	CHECK(s.speed_valid && fabs(s.speed_mps - 5.14444) < 1e-3);
	CHECK(s.bearing_valid && near(s.bearing_deg, 84.4));
	CHECK(s.count == 9);

	unsigned used = 0, l5 = 0, galileo = 0;
	bool sat25_untracked = false;
	for (unsigned i = 0; i < s.count; i++) {
		Nmea::Satellite const &sat = s.satellites[i];
		if (sat.used) used++;
		if (!strcmp(sat.band, "L5")) l5++;
		if (sat.system == Nmea::System::GALILEO) {
			galileo++;
			CHECK(!strcmp(sat.band, "E1"));
		}
		if (sat.system == Nmea::System::GPS && sat.id == 25)
			sat25_untracked = sat.cn0 == -1 && !sat.used;
	}
	CHECK(used == 4 + 2 + 2);   /* GPS L1 4, GPS L5 04 and 09, Galileo 2 */
	CHECK(l5 == 2);
	CHECK(galileo == 2);
	CHECK(sat25_untracked);

	/* no fix: time only, satellites without a fix are never 'used' */
	CHECK(!p.feed("$GPGSA,A,1,,,,,,,,,,,,,,,*1E"));
	CHECK(p.feed("$GPRMC,123520.00,V,,,,,,,141226,,,N*78"));
	CHECK(p.state().fix == Nmea::Fix::NONE);
	CHECK(!p.state().speed_valid);

	/* a wrong checksum is ignored */
	CHECK(!p.feed("$GPRMC,123521.00,A,4807.038,N,01131.000,E,1.0,1.0,141226,,,A*00"));
	CHECK(p.state().hour == 12 && near(p.state().second, 20));

	/*
	 * One GSV cycle of a talker over several signals (the numbering of
	 * the sentences counts all of them): the list of each signal is that
	 * of the last cycle, it never grows from cycle to cycle
	 */
	{
		Nmea::Parser q { };
		for (unsigned e = 0; e < 5; e++) {
			q.feed("$GAGSV,2,1,05,02,45,123,30,07,30,200,28,13,20,060,25,26,55,210,32,7");
			q.feed("$GAGSV,2,2,05,13,20,060,24,,,,,,,,,,,,,1");
			q.feed("$GPRMC,123522.00,V,,,,,,,141226,,,N");
		}
		unsigned e1 = 0, e5a = 0;
		for (unsigned i = 0; i < q.state().count; i++) {
			Nmea::Satellite const &sat = q.state().satellites[i];
			if (!strcmp(sat.band, "E1"))  e1++;
			if (!strcmp(sat.band, "E5a")) e5a++;
		}
		CHECK(q.state().count == 5);
		CHECK(e1 == 4);
		CHECK(e5a == 1);
	}

	/*
	 * The receiver numbers BeiDou from 201 on (like gpsd of the Pixel):
	 * a satellite has its number within its system, in view and in use
	 */
	{
		Nmea::Parser q { };
		q.feed("$BDGSA,A,3,230,,,,,,,,,,,,2.5,1.3,2.1");
		q.feed("$BDGSV,1,1,01,230,40,083,19");
		q.feed("$GNRMC,123523.00,A,4807.038,N,01131.000,E,0.0,0.0,141226,,,A");
		CHECK(q.state().count == 1);
		Nmea::Satellite const &sat = q.state().satellites[0];
		CHECK(sat.system == Nmea::System::BEIDOU);
		CHECK(sat.id == 30);
		CHECK(sat.used);
	}

	/*
	 * An epoch of gpsd of the Pixel 7 (2026-12-17): the talker names the
	 * system, the last field of GSA and GSV the signal (none: the primary
	 * one), $PSSGR,GSA has both and also covers GLONASS, which has no GSA.
	 * Galileo is numbered from 101 on.
	 */
	{
		char const *pixel[] = {
		"$GPGGA,232516.00,4722.614000,N,00832.502000,E,1,19,0.4,428.8,M,48.0,M,,*65",
		"$PSSGR,GSA,A,3,01,02,17,19,,,,,,,,,1.9,1.4,1.3,1,1*4E",
		"$PSSGR,GSA,A,3,08,,,,,,,,,,,,1.9,1.4,1.3,1,8*42",
		"$PSSGR,GSA,A,3,,,,,,,,,,,,,1.9,1.4,1.3,1,9*4B",
		"$PSSGR,GSA,A,3,66,,,,,,,,,,,,1.9,1.4,1.3,2,1*40",
		"$PSSGR,GSA,A,3,,,,,,,,,,,,,1.9,1.4,1.3,5,1*47",
		"$PSSGR,GSA,A,3,,,,,,,,,,,,,1.9,1.4,1.3,5,8*4E",
		"$PSSGR,GSA,A,3,,,,,,,,,,,,,1.9,1.4,1.3,5,9*4F",
		"$PSSGR,GSA,A,3,213,228,238,,,,,,,,,,1.9,1.4,1.3,4,1*77",
		"$PSSGR,GSA,A,3,213,228,233,238,,,,,,,,,1.9,1.4,1.3,4,5*41",
		"$PSSGR,GSA,A,3,,,,,,,,,,,,,1.9,1.4,1.3,4,3*44",
		"$PSSGR,GSA,A,3,110,111,125,128,,,,,,,,,1.9,1.4,1.3,3,7*4B",
		"$PSSGR,GSA,A,3,111,116,125,128,,,,,,,,,1.9,1.4,1.3,3,1*4B",
		"$PSSGR,GSA,A,3,,,,,,,,,,,,,1.9,1.4,1.3,6,1*44",
		"$GPGSV,5,1,14,01,83,068,26,02,60,118,28,17,36,304,40,32,22,043,20*7A",
		"$GPGSV,5,2,14,04,19,189,30,08,15,175,27,28,15,083,22,22,14,285,17*77",
		"$GPGSV,5,3,14,19,12,321,27*44",
		"$GPGSV,5,4,14,01,,,18,32,,,14,04,,,20,08,,,25,8*6C",
		"$GPGSV,5,5,14,28,,,23,8*63",
		"$GLGSV,1,1,01,66,77,169,35*5C",
		"$BDGSV,4,1,15,242,80,127,14,238,76,237,34,214,61,063,23,213,59,295,39*61",
		"$BDGSV,4,2,15,221,36,050,17,233,32,215,31,228,30,307,31,207,10,067,*62",
		"$BDGSV,4,3,15,242,,,19,238,,,36,214,,,14,213,,,29,5*7B",
		"$BDGSV,4,4,15,221,,,14,233,,,34,228,,,31,5*4E",
		"$GAGSV,5,1,18,110,75,329,27,112,71,074,13,111,48,297,34,128,44,142,27*60",
		"$GAGSV,5,2,18,129,23,043,14,125,21,273,35,133,19,101,15,102,11,326,24*65",
		"$GAGSV,5,3,18,116,10,227,20,106,10,184,*6E",
		"$GAGSV,5,4,18,110,,,22,112,,,16,111,,,30,128,,,24,1*77",
		"$GAGSV,5,5,18,129,,,13,125,,,27,133,,,15,116,,,35,1*72",
		"$GPGSA,A,3,01,02,17,19,,,,,,,,,1.9,1.4,1.3*30",
		"$GPGSA,A,3,08,,,,,,,,,,,,1.9,1.4,1.3,8*21",
		"$GPGSA,A,3,,,,,,,,,,,,,1.9,1.4,1.3,9*28",
		"$QZGSA,A,3,,,,,,,,,,,,,1.9,1.4,1.3*21",
		"$QZGSA,A,3,,,,,,,,,,,,,1.9,1.4,1.3,8*35",
		"$QZGSA,A,3,,,,,,,,,,,,,1.9,1.4,1.3,9*34",
		"$BDGSA,A,3,213,228,238,,,,,,,,,,1.9,1.4,1.3*1D",
		"$BDGSA,A,3,213,228,233,238,,,,,,,,,1.9,1.4,1.3,5*36",
		"$BDGSA,A,3,,,,,,,,,,,,,1.9,1.4,1.3,3*33",
		"$GAGSA,A,3,110,111,125,128,,,,,,,,,1.9,1.4,1.3*20",
		"$GAGSA,A,3,111,116,125,128,,,,,,,,,1.9,1.4,1.3,1*3B",
		"$NCGSA,A,3,,,,,,,,,,,,,1.9,1.4,1.3,1*3A",
		"$GNGSA,A,3,01,02,17,19,,,,,,,,,1.9,1.4,1.3*2E",
		"$GPRMC,232515.00,A,4722.614000,N,00832.502000,E,000.0,,161226,,,A*7C",
		};
		Nmea::Parser q { };
		for (char const *l : pixel) q.feed(l);
		Nmea::State const &st = q.state();

		auto find = [&] (Nmea::System sys, unsigned id, char const *band) -> Nmea::Satellite const * {
			for (unsigned i = 0; i < st.count; i++) {
				Nmea::Satellite const &sat = st.satellites[i];
				if (sat.system == sys && sat.id == id && !strcmp(sat.band, band)) return &sat;
			}
			return nullptr;
		};
		auto used = [&] (Nmea::System sys, unsigned id, char const *band) {
			Nmea::Satellite const *sat = find(sys, id, band);
			return sat && sat->used; };

		using S = Nmea::System;
		CHECK(st.fix == Nmea::Fix::FIX_3D && st.used == 19);
		CHECK(used(S::GPS, 1, "L1") && used(S::GPS, 8, "L5") && !used(S::GPS, 8, "L1"));
		CHECK(used(S::BEIDOU, 33, "B2a") && find(S::BEIDOU, 33, "B1") && !used(S::BEIDOU, 33, "B1"));
		CHECK(used(S::GALILEO, 16, "E5a") && find(S::GALILEO, 16, "E1") && !used(S::GALILEO, 16, "E1"));
		CHECK(used(S::GALILEO, 10, "E1"));
		CHECK(used(S::GLONASS, 66, "G1"));

		bool galileo_numbers = true;
		for (unsigned i = 0; i < st.count; i++)
			if (st.satellites[i].system == S::GALILEO && st.satellites[i].id > 36)
				galileo_numbers = false;
		CHECK(galileo_numbers);

		/* satellites, not their signals */
		CHECK(st.satellites_with([] (Nmea::Satellite const &s) { return s.used; }) == 15);
		CHECK(st.satellites_with([] (Nmea::Satellite const &s) { return s.cn0 > 0; }) == 26);
		CHECK(st.satellites_with([] (Nmea::Satellite const &)  { return true; }) == 28);
	}

	printf(failed ? "%u FAILED\n" : "all passed\n", failed);
	return failed ? 1 : 0;
}
