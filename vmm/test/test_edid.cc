/*
 * \brief  Host test of the EDID of the virtio-gpu display:
 *         c++ -I../src test_edid.cc && ./a.out [<file to write the EDID to>]
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <edid.h>
#include <stdio.h>

static unsigned failed;

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failed++; } } while (0)

int main(int argc, char **argv)
{
	Edid::Timing const t { 1080, 2218, 30 };
	CHECK(t.valid());

	uint8_t e[Edid::SIZE];
	Edid::generate(e, t);

	/* header and checksum */
	CHECK(e[0] == 0 && e[1] == 0xff && e[7] == 0);
	unsigned sum = 0;
	for (uint8_t b : e) sum += b;
	CHECK(sum % 256 == 0);

	/* the detailed timing decodes to the mode */
	uint8_t const *d = &e[54];
	unsigned const clock   = (d[0] | d[1] << 8) * 10000u;
	unsigned const h       = d[2] | (d[4] >> 4) << 8;
	unsigned const h_blank = d[3] | (d[4] & 0xf) << 8;
	unsigned const v       = d[5] | (d[7] >> 4) << 8;
	unsigned const v_blank = d[6] | (d[7] & 0xf) << 8;
	CHECK(h == 1080);
	CHECK(v == 2218);
	double const hz = double(clock) / ((h + h_blank) * (v + v_blank));
	printf("mode %ux%u, blank %u/%u, clock %u Hz, %.3f Hz\n", h, v, h_blank, v_blank, clock, hz);
	CHECK(hz > 29.9 && hz < 30.1);

	/* 60 Hz and the limits */
	CHECK((Edid::Timing { 1080, 2400, 60 }).valid());
	CHECK(!(Edid::Timing { 1080, 2218, 0 }).valid());
	CHECK(!(Edid::Timing { 5000, 2218, 30 }).valid());

	if (argc > 1) {
		FILE *f = fopen(argv[1], "wb");
		if (f) { fwrite(e, 1, sizeof(e), f); fclose(f); }
	}

	if (failed) { printf("%u failed\n", failed); return 1; }
	printf("all passed\n");
	return 0;
}
