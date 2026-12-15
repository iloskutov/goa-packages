/*
 * \brief  bionic's libm, rand, and time conversions on Genode's libc
 *
 * The functions have the same ABI in bionic and in FreeBSD's libc (struct
 * tm included, both with tm_gmtoff and tm_zone), so their addresses are
 * exported as they are.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <android_rt/runtime.h>

#include <math.h>
#include <stdlib.h>
#include <time.h>

using namespace Android_rt;

extern "C" {
	void   sincos (double, double *, double *);
	void   sincosf(float,  float *,  float *);
	time_t timelocal(struct tm *);
}

#define MATH(fn) { #fn, (void *)static_cast<double (*)(double)>(::fn) }, \
                 { #fn "f", (void *)static_cast<float (*)(float)>(::fn##f) }

static Export const exports[] = {
	MATH(acos), MATH(asin), MATH(atan), MATH(cos), MATH(sin), MATH(tan),
	MATH(exp),  MATH(exp2), MATH(log),  MATH(log10),
	{ "atan2",    (void *)static_cast<double (*)(double, double)>(::atan2) },
	{ "atan2f",   (void *)static_cast<float  (*)(float,  float)> (::atan2f) },
	{ "pow",      (void *)static_cast<double (*)(double, double)>(::pow) },
	{ "powf",     (void *)static_cast<float  (*)(float,  float)> (::powf) },
	{ "fmod",     (void *)static_cast<double (*)(double, double)>(::fmod) },
	{ "fmodf",    (void *)static_cast<float  (*)(float,  float)> (::fmodf) },
	{ "remainderf", (void *)static_cast<float (*)(float, float)>(::remainderf) },
	{ "log1pf",   (void *)static_cast<float  (*)(float)>       (::log1pf) },
	{ "modf",     (void *)static_cast<double (*)(double, double *)>(::modf) },
	{ "frexp",    (void *)static_cast<double (*)(double, int *)>(::frexp) },
	{ "frexpf",   (void *)static_cast<float  (*)(float,  int *)>(::frexpf) },
	{ "ldexp",    (void *)static_cast<double (*)(double, int)>(::ldexp) },
	{ "ldexpf",   (void *)static_cast<float  (*)(float,  int)>(::ldexpf) },
	{ "sincos",   (void *)::sincos },
	{ "sincosf",  (void *)::sincosf },
	{ "rand",     (void *)::rand },
	{ "srand",    (void *)::srand },
	{ "timegm",   (void *)::timegm },
	{ "timelocal",(void *)::timelocal },
	{ "difftime", (void *)::difftime },
	{ "strptime", (void *)::strptime },
};

Export_group Android_rt::math_exports() { return { exports, sizeof(exports) / sizeof(exports[0]) }; }
