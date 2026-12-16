/*
 * \brief  Host test of the update policy: c++ -I../src test_lto.cc && ./a.out
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <lto.h>
#include <stdio.h>
#include <string.h>

static unsigned failed;

#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #__VA_ARGS__); failed++; } } while (0)

int main()
{
	using namespace Lto;

	/* UTC text and seconds since 1970 */
	{
		char buf[Utc::LEN];

		Utc::format(0, buf);
		CHECK(!strcmp(buf, "1970-01-01 00:00:00"));

		Utc::format(1797460260, buf);
		CHECK(!strcmp(buf, "2026-12-16 22:31:00"));

		/* 29 February of a leap year, the last second of a year */
		Utc::format(951782400, buf);
		CHECK(!strcmp(buf, "2000-02-29 00:00:00"));
		Utc::format(1798761599, buf);
		CHECK(!strcmp(buf, "2026-12-31 23:59:59"));

		CHECK(Utc::parse("2026-12-16 22:31:00") == 1797460260);
		CHECK(Utc::parse("2000-02-29 00:00:00") == 951782400);
		CHECK(Utc::parse("1970-01-01 00:00:00") == 0);

		/* every day of four years round trip */
		bool round = true;
		for (long t = 1704067200; t < 1704067200 + 4*366*DAY_S; t += DAY_S + 3599) {
			Utc::format(t, buf);
			round &= Utc::parse(buf) == t;
		}
		CHECK(round);

		/* malformed or missing text: never checked */
		CHECK(Utc::parse("")                    == 0);
		CHECK(Utc::parse("2026-12-16")          == 0);
		CHECK(Utc::parse("2026-13-16 22:31:00") == 0);
		CHECK(Utc::parse("2026-12-16 24:00:00") == 0);
		CHECK(Utc::parse("2026-12-16T22:31:00") == 0);
		CHECK(Utc::parse("2026-12-16 22:31:00x") == 0);
		CHECK(Utc::parse(nullptr)               == 0);
	}

	/* when the next check is due, in seconds from now */
	{
		long const now = 1797460260;

		Check valid { .file_valid = true, .same_url = true, .checked = now - 3600 };

		CHECK(valid.due_in(now) == DAY_S - 3600);

		/* once a day */
		CHECK(Check { true, true, now - DAY_S     }.due_in(now) == 0);
		CHECK(Check { true, true, now - DAY_S + 1 }.due_in(now) == 1);
		CHECK(Check { true, true, now - 3*DAY_S   }.due_in(now) == 0);
		CHECK(Check { true, true, now             }.due_in(now) == DAY_S);

		/* at once: no file, another file than the manifest's, another URL */
		CHECK(Check { false, true,  now }.due_in(now) == 0);
		CHECK(Check { true,  false, now }.due_in(now) == 0);

		/* never checked */
		CHECK(Check { true, true, 0 }.due_in(now) == 0);

		/* a check in the future: the clock went back, check at once */
		CHECK(Check { true, true, now + 60 }.due_in(now) == 0);
	}

	/* retries after a failed check: 30 s doubling up to 15 min */
	{
		Retry r { };
		CHECK(r.next_s() == 30);
		CHECK(r.next_s() == 60);
		CHECK(r.next_s() == 120);
		CHECK(r.next_s() == 240);
		CHECK(r.next_s() == 480);
		CHECK(r.next_s() == 900);
		CHECK(r.next_s() == 900);
		r.reset();
		CHECK(r.next_s() == 30);
	}

	/* the size of a plausible LTO file */
	{
		CHECK(!plausible_size(0));
		CHECK(!plausible_size(MIN_SIZE - 1));
		CHECK( plausible_size(177203));
		CHECK( plausible_size(MAX_SIZE));
		CHECK(!plausible_size(MAX_SIZE + 1));
	}

	if (failed) { printf("%u failed\n", failed); return 1; }
	printf("all passed\n");
	return 0;
}
