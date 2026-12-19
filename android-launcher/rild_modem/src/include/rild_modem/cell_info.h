/*
 * \brief  rild_modem: the cells of the channel 'cell_info'
 * \date   2026-12-19
 *
 * The cells of IRadio's cell lists (getCellInfoList, the indication
 * cellInfoList) as the report shows them: per RAT the values of its
 * CellIdentity* and *SignalStrength in the units of the report (dBm, dB),
 * each NONE when the modem reports it unavailable or out of its range. The
 * ranges are those of Android's CellIdentity* and CellSignalStrength*
 * classes, which turn the "unknown" values of the AIDL (INT_MAX, LONG_MAX,
 * 0xff, 99, 255) and implausible ones into CellInfo.UNAVAILABLE alike.
 *
 * Free of the generated radio_aidl types: the conversions take any structs
 * with the fields of the AIDL parcelables.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _INCLUDE__RILD_MODEM__CELL_INFO_H_
#define _INCLUDE__RILD_MODEM__CELL_INFO_H_

#include <stdint.h>

namespace Rild_modem {

	struct Cell;
	struct Cell_list;
}


struct Rild_modem::Cell
{
	enum class Rat { GSM, WCDMA, LTE, NR };

	static constexpr int64_t NONE = INT64_MIN;

	Rat  rat     = Rat::LTE;
	bool serving = false;   /* CellInfo.registered */

	char mcc[4] { };        /* "" if unknown */
	char mnc[4] { };

	/*
	 * The report's attribute per RAT:  gsm    wcdma   lte     nr
	 */
	int64_t area    = NONE;          /* lac    lac     tac     tac     */
	int64_t id      = NONE;          /* cid    cid     ci      nci     */
	int64_t pci     = NONE;          /* bsic   psc     pci     pci     */
	int64_t channel = NONE;          /* arfcn  uarfcn  earfcn  nrarfcn */
	int64_t power   = NONE;          /* rssi   rscp    rsrp    ss_rsrp (dBm) */
	int64_t quality = NONE;          /* -      -       rsrq    -       (dB)  */

	static int64_t in_range(int64_t v, int64_t lo, int64_t hi) {
		return (v >= lo && v <= hi) ? v : NONE; }

	/* a value the AIDL gives multiplied by -1 */
	static int64_t negated(int32_t v, int64_t lo, int64_t hi) {
		return in_range(-int64_t(v), lo, hi); }

	/* a value of TS 27.007 (ASU), 'max' and above are unknown */
	static int64_t from_asu(int32_t asu, int32_t max, int64_t offset, int64_t factor) {
		return (asu >= 0 && asu <= max) ? offset + factor*asu : NONE; }

	/* MCC of 3 digits, MNC of 2 or 3, as the modem writes them ("03") */
	void plmn(char const *mcc_in, char const *mnc_in)
	{
		auto digits = [] (char const *s, unsigned min, unsigned max, char *out) {
			unsigned n = 0;
			for (; s && s[n]; n++)
				if (n == max || s[n] < '0' || s[n] > '9') return;
			if (n < min) return;
			for (unsigned i = 0; i < n; i++) out[i] = s[i];
			out[n] = 0;
		};
		digits(mcc_in, 3, 3, mcc);
		if (mcc[0]) digits(mnc_in, 2, 3, mnc);
	}

	template <typename ID, typename SS>
	static Cell gsm(bool serving, ID const &id, SS const &ss)
	{
		Cell c { };
		c.rat     = Rat::GSM;
		c.serving = serving;
		c.plmn(id.mcc.string(), id.mnc.string());
		c.area    = in_range(id.lac,   0, 65535);
		c.id      = in_range(id.cid,   0, 65535);
		c.pci     = in_range(id.bsic,  0, 63);
		c.channel = in_range(id.arfcn, 0, 65535);
		c.power   = from_asu(ss.signalStrength, 31, -113, 2);
		return c;
	}

	template <typename ID, typename SS>
	static Cell wcdma(bool serving, ID const &id, SS const &ss)
	{
		Cell c { };
		c.rat     = Rat::WCDMA;
		c.serving = serving;
		c.plmn(id.mcc.string(), id.mnc.string());
		c.area    = in_range(id.lac,    0, 65535);
		c.id      = in_range(id.cid,    0, 268435455);
		c.pci     = in_range(id.psc,    0, 511);
		c.channel = in_range(id.uarfcn, 0, 16383);
		c.power   = from_asu(ss.rscp, 96, -120, 1);
		return c;
	}

	template <typename ID, typename SS>
	static Cell lte(bool serving, ID const &id, SS const &ss)
	{
		Cell c { };
		c.rat     = Rat::LTE;
		c.serving = serving;
		c.plmn(id.mcc.string(), id.mnc.string());
		c.area    = in_range(id.tac,    0, 65535);
		c.id      = in_range(id.ci,     0, 268435455);
		c.pci     = in_range(id.pci,    0, 503);
		c.channel = in_range(id.earfcn, 0, 262143);
		c.power   = negated(ss.rsrp, -140, -43);
		c.quality = negated(ss.rsrq, -34, 3);
		return c;
	}

	template <typename ID, typename SS>
	static Cell nr(bool serving, ID const &id, SS const &ss)
	{
		Cell c { };
		c.rat     = Rat::NR;
		c.serving = serving;
		c.plmn(id.mcc.string(), id.mnc.string());
		c.area    = in_range(id.tac,     0, 16777215);
		c.id      = in_range(id.nci,     0, 68719476735);
		c.pci     = in_range(id.pci,     0, 1007);
		c.channel = in_range(id.nrarfcn, 0, 3279165);
		c.power   = negated(ss.ssRsrp, -140, -44);
		return c;
	}
};


struct Rild_modem::Cell_list
{
	enum { MAX = 16 };   /* the capacity of the AIDL lists */

	Cell     cells[MAX] { };
	unsigned count = 0;

	void add(Cell const &c) { if (count < MAX) cells[count++] = c; }

	bool registered() const
	{
		for (unsigned i = 0; i < count; i++)
			if (cells[i].serving) return true;
		return false;
	}
};

#endif /* _INCLUDE__RILD_MODEM__CELL_INFO_H_ */
