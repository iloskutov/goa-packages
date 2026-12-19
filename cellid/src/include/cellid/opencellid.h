/*
 * \brief  A line of OpenCellID's CSV files
 * \date   2026-12-19
 *
 * The country files, the full file and the daily diffs share the columns
 * radio, mcc, net, area, cell, unit, lon, lat, range, samples, changeable,
 * created, updated, averageSignal (changeable and averageSignal are
 * deprecated, always 1 and 0). 'area' is the LAC or TAC, 'cell' the
 * cell's global id (UMTS: RNC and cell, LTE: ECI, NR: NCI), 'unit' the
 * PSC or PCI, 'range' in m, 'created' and 'updated' Unix times.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _INCLUDE__CELLID__OPENCELLID_H_
#define _INCLUDE__CELLID__OPENCELLID_H_

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace Opencellid {

	struct Row
	{
		char     radio[8];      /* GSM, UMTS, LTE, NR, CDMA */
		unsigned mcc, net;
		uint64_t area, cell;
		int      unit;          /* -1 if empty */
		double   lon, lat;
		unsigned range, samples;
		uint64_t created, updated;
	};

	/* the line's fields into 'row', false for a header or a broken line */
	inline bool parse(char const *line, Row &row)
	{
		enum { FIELDS = 14 };
		char const *f[FIELDS];
		unsigned n = 0;
		f[n++] = line;
		for (char const *p = line; *p && *p != '\n' && *p != '\r'; p++)
			if (*p == ',' && n < FIELDS) f[n++] = p + 1;
		if (n < 13)
			return false;

		/* the radio: letters up to the first comma */
		size_t len = size_t(f[1] - f[0] - 1);
		if (!len || len >= sizeof(row.radio))
			return false;
		for (size_t i = 0; i < len; i++)
			if (f[0][i] < 'A' || f[0][i] > 'Z') return false;
		memcpy(row.radio, f[0], len);
		row.radio[len] = 0;

		auto number = [&] (unsigned i, bool &ok) -> uint64_t {
			char *end = nullptr;
			uint64_t const v = strtoull(f[i], &end, 10);
			if (end == f[i]) ok = false;
			return v;
		};
		auto real = [&] (unsigned i, bool &ok) -> double {
			char *end = nullptr;
			double const v = strtod(f[i], &end);
			if (end == f[i]) ok = false;
			return v;
		};

		bool ok = true, unit_ok = true;
		row.mcc     = unsigned(number(1, ok));
		row.net     = unsigned(number(2, ok));
		row.area    = number(3, ok);
		row.cell    = number(4, ok);
		row.unit    = int(number(5, unit_ok));
		row.lon     = real(6, ok);
		row.lat     = real(7, ok);
		row.range   = unsigned(number(8, ok));
		row.samples = unsigned(number(9, ok));
		row.created = number(11, ok);
		row.updated = number(12, ok);
		if (!unit_ok) row.unit = -1;

		return ok && row.mcc && row.lat >= -90 && row.lat <= 90
		          && row.lon >= -180 && row.lon <= 180;
	}

	/* the RAT of rild_modem's 'cell_info' of OpenCellID's radio, or none */
	inline char const *rat_of_radio(char const *radio)
	{
		if (strcmp(radio, "GSM")  == 0) return "gsm";
		if (strcmp(radio, "UMTS") == 0) return "wcdma";
		if (strcmp(radio, "LTE")  == 0) return "lte";
		if (strcmp(radio, "NR")   == 0) return "nr";
		return nullptr;
	}

	/* the credit that every report from the data carries */
	static constexpr char const
		*ATTRIBUTION_TEXT    = "Cell tower data from OpenCellID, licensed under CC BY-SA 4.0.",
		*ATTRIBUTION_SOURCE  = "https://opencellid.org",
		*ATTRIBUTION_LICENSE = "https://creativecommons.org/licenses/by-sa/4.0/";
}

#endif /* _INCLUDE__CELLID__OPENCELLID_H_ */
