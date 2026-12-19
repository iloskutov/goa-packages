/*
 * \brief  Host test of the parser of OpenCellID's lines:
 *         c++ -I../src/include test_cellid.cc && ./a.out
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <cellid/opencellid.h>
#include <math.h>
#include <stdio.h>

static unsigned failed;

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failed++; } } while (0)

static bool near(double a, double b, double eps) { return fabs(a - b) < eps; }

int main()
{
	Opencellid::Row r { };

	CHECK(Opencellid::parse("LTE,228,2,40200,20816128,0,8.7263,47.4991,556,29,1,1377700295,1785846673,0\n", r));
	CHECK(strcmp(r.radio, "LTE") == 0);
	CHECK(r.mcc == 228 && r.net == 2 && r.area == 40200 && r.cell == 20816128);
	CHECK(r.unit == 0);
	CHECK(near(r.lon, 8.7263, 1e-9) && near(r.lat, 47.4991, 1e-9));
	CHECK(r.range == 556 && r.samples == 29);
	CHECK(r.created == 1377700295 && r.updated == 1785846673);

	/* an empty unit (GSM), a 64-bit NR cell id */
	CHECK(Opencellid::parse("GSM,228,1,1,2,,7.1,46.1,1000,3,1,1,2,0", r));
	CHECK(r.unit == -1);
	CHECK(Opencellid::parse("NR,228,1,1,68719476735,5,7.1,46.1,1000,3,1,1,2,0", r));
	CHECK(r.cell == 68719476735ULL);

	/* a header, a short line, a broken number, a latitude out of range */
	CHECK(!Opencellid::parse("radio,mcc,net,area,cell,unit,lon,lat,range,samples,changeable,created,updated,averageSignal", r));
	CHECK(!Opencellid::parse("LTE,228,2,40200", r));
	CHECK(!Opencellid::parse("LTE,x,2,40200,1,0,8.7,47.4,556,29,1,1,2,0", r));
	CHECK(!Opencellid::parse("LTE,228,2,40200,1,0,8.7,97.4,556,29,1,1,2,0", r));

	CHECK(strcmp(Opencellid::rat_of_radio("UMTS"), "wcdma") == 0);
	CHECK(Opencellid::rat_of_radio("CDMA") == nullptr);

	if (failed) { printf("%u failed\n", failed); return 1; }
	printf("all passed\n");
	return 0;
}
