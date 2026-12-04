/*
 * \brief  Test of ICU on Genode
 * \date   2026-11-29
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <string>
#include <memory>

#include <unicode/uversion.h>
#include <unicode/udata.h>
#include <unicode/uclean.h>
#include <unicode/brkiter.h>
#include <unicode/locid.h>
#include <unicode/numfmt.h>
#include <unicode/coll.h>
#include <unicode/timezone.h>
#include <unicode/smpdtfmt.h>
#include <unicode/normalizer2.h>
#include <unicode/unistr.h>

using namespace icu;

static std::string utf8(UnicodeString const &s)
{
	std::string out;
	s.toUTF8String(out);
	return out;
}

static int failed = 0;

static void check(char const *what, UErrorCode status)
{
	if (U_FAILURE(status)) {
		printf("%s: FAILED: %s\n", what, u_errorName(status));
		failed++;
	}
}

int main()
{
	setvbuf(stdout, nullptr, _IOLBF, 0);

	UErrorCode status = U_ZERO_ERROR;

	UVersionInfo version;
	char         version_str[U_MAX_VERSION_STRING_LENGTH];
	u_getVersion(version);
	u_versionToString(version, version_str);
	printf("ICU version: %s, data directory: %s\n", version_str, u_getDataDirectory());

	u_init(&status);
	check("u_init (loading the data)", status);
	if (U_FAILURE(status))
		return 1;

	{
		/* word break iterator */
		status = U_ZERO_ERROR;
		UnicodeString text = UnicodeString::fromUTF8("Hello, Genode world! Ünïcödé 123.");
		std::unique_ptr<BreakIterator> words(
			BreakIterator::createWordInstance(Locale::getEnglish(), status));
		check("BreakIterator::createWordInstance", status);
		if (words) {
			words->setText(text);
			std::string list;
			int32_t start = words->first();
			for (int32_t end = words->next(); end != BreakIterator::DONE;
			     start = end, end = words->next()) {
				if (words->getRuleStatus() == UBRK_WORD_NONE)
					continue;
				list += "[" + utf8(UnicodeString(text, start, end - start)) + "]";
			}
			printf("words: %s\n", list.c_str());
		}
	}

	{
		/* number formatting */
		for (char const *name : { "en_US", "de_DE", "fr_FR", "hi_IN" }) {
			status = U_ZERO_ERROR;
			Locale locale(name);
			std::unique_ptr<NumberFormat> nf(NumberFormat::createInstance(locale, status));
			check("NumberFormat::createInstance", status);
			std::unique_ptr<NumberFormat> cf(NumberFormat::createCurrencyInstance(locale, status));
			check("NumberFormat::createCurrencyInstance", status);
			if (nf && cf) {
				UnicodeString n, c, display_name;
				nf->format(1234567.891, n);
				cf->format(1234.5, c);
				printf("number %s (%s): %s, currency: %s\n", name,
				       utf8(locale.getDisplayName(Locale::getEnglish(), display_name)).c_str(),
				       utf8(n).c_str(), utf8(c).c_str());
			}
		}
	}

	{
		/* collation: 'ä' sorts after 'z' in Swedish, before it in German */
		UnicodeString a = UnicodeString::fromUTF8("ä");
		UnicodeString z = UnicodeString::fromUTF8("z");
		for (char const *name : { "de", "sv" }) {
			status = U_ZERO_ERROR;
			std::unique_ptr<Collator> coll(Collator::createInstance(Locale(name), status));
			check("Collator::createInstance", status);
			if (coll) {
				UCollationResult r = coll->compare(a, z, status);
				check("Collator::compare", status);
				printf("collator %s: compare(\"ä\", \"z\") = %d\n", name, int(r));
			}
		}
	}

	{
		/* time zones and date formatting */
		status = U_ZERO_ERROR;
		std::unique_ptr<TimeZone> def(TimeZone::createDefault());
		UnicodeString id;
		printf("default time zone: %s\n", utf8(def->getID(id)).c_str());
		UnicodeString host_id;
		std::unique_ptr<TimeZone> host(TimeZone::detectHostTimeZone());
		printf("host time zone: %s\n", utf8(host->getID(host_id)).c_str());

		std::unique_ptr<TimeZone> berlin(TimeZone::createTimeZone("Europe/Berlin"));
		UnicodeString berlin_id;
		printf("Europe/Berlin: id %s, raw offset %d ms\n",
		       utf8(berlin->getID(berlin_id)).c_str(), berlin->getRawOffset());

		UnicodeString tz_version = UnicodeString::fromUTF8(TimeZone::getTZDataVersion(status));
		check("TimeZone::getTZDataVersion", status);
		printf("tz data version: %s\n", utf8(tz_version).c_str());

		UDate const date = 1795953600000.0;  /* 2026-11-29 12:00:00 UTC */
		for (char const *name : { "en_US", "de_DE", "ja_JP" }) {
			status = U_ZERO_ERROR;
			std::unique_ptr<DateFormat> df(
				DateFormat::createDateTimeInstance(DateFormat::kFull, DateFormat::kLong,
				                                   Locale(name)));
			if (!df) { printf("DateFormat %s: FAILED\n", name); failed++; continue; }
			df->setTimeZone(*berlin);
			UnicodeString s;
			df->format(date, s);
			printf("date %s: %s\n", name, utf8(s).c_str());
		}

		status = U_ZERO_ERROR;
		SimpleDateFormat iso(UnicodeString("yyyy-MM-dd'T'HH:mm:ssXXX"), Locale::getRoot(), status);
		check("SimpleDateFormat", status);
		iso.setTimeZone(*TimeZone::getGMT());
		UnicodeString s;
		iso.format(date, s);
		printf("date ISO (GMT): %s\n", utf8(s).c_str());
	}

	{
		/* normalization */
		status = U_ZERO_ERROR;
		Normalizer2 const *nfc = Normalizer2::getNFCInstance(status);
		check("Normalizer2::getNFCInstance", status);
		Normalizer2 const *nfkd = Normalizer2::getNFKDInstance(status);
		check("Normalizer2::getNFKDInstance", status);
		if (nfc && nfkd) {
			UnicodeString decomposed = UnicodeString::fromUTF8("e\xcc\x81");  /* e + U+0301 */
			UnicodeString composed   = nfc->normalize(decomposed, status);
			UnicodeString ligature   = nfkd->normalize(UnicodeString::fromUTF8("\xef\xac\x81"), status); /* U+FB01 */
			check("Normalizer2::normalize", status);
			printf("NFC(e + U+0301): length %d -> %d, U+%04X; NFKD(U+FB01) = \"%s\"\n",
			       decomposed.length(), composed.length(), composed.char32At(0),
			       utf8(ligature).c_str());
		}
	}

	{
		/* case mapping with a locale */
		UnicodeString s = UnicodeString::fromUTF8("istanbul");
		printf("upper (tr): %s, upper (en): %s\n",
		       utf8(UnicodeString(s).toUpper(Locale("tr"))).c_str(),
		       utf8(UnicodeString(s).toUpper(Locale("en"))).c_str());
	}

	u_cleanup();

	printf("test-icu %s\n", failed ? "failed" : "succeeded");
	return failed ? 1 : 0;
}
