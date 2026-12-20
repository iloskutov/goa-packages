/*
 * \brief  The merged demand of the clients for positions
 * \date   2026-12-19
 *
 * As Android's LocationRequest: each client asks for an interval and an
 * accuracy, the service serves the shortest interval and the highest
 * accuracy of the live requests. A request is live until 'timeout_ms'
 * after it was last seen: clients repeat it while they need positions.
 * All clients report into the one channel 'location_request', so the
 * service tells them apart by the name each one gives ('client').
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _INCLUDE__LOCATION__DEMAND_H_
#define _INCLUDE__LOCATION__DEMAND_H_

#include <stdint.h>
#include <string.h>

namespace Location {

	enum class Accuracy { NONE, LOW, BALANCED, HIGH };

	inline char const *name(Accuracy a)
	{
		switch (a) {
		case Accuracy::LOW:      return "low";
		case Accuracy::BALANCED: return "balanced";
		case Accuracy::HIGH:     return "high";
		case Accuracy::NONE:     break;
		}
		return "none";
	}

	/* the sources a demand uses: GNSS for 'high', else the cells */
	inline char const *use_name(Accuracy a)
	{
		return a == Accuracy::NONE ? "none" : a == Accuracy::HIGH ? "gnss" : "cell";
	}

	/* an unknown name asks for 'balanced', as Android's default */
	inline Accuracy accuracy_of(char const *s)
	{
		if (strcmp(s, "high") == 0) return Accuracy::HIGH;
		if (strcmp(s, "low")  == 0) return Accuracy::LOW;
		return Accuracy::BALANCED;
	}

	struct Demand;
}


struct Location::Demand
{
	enum { MAX_CLIENTS = 16, NAME_LEN = 32, MIN_INTERVAL_MS = 100 };

	struct Merged
	{
		Accuracy accuracy;      /* NONE: no live request */
		unsigned interval_ms;
		unsigned clients;       /* with a live request */
	};

	struct Entry
	{
		char     client[NAME_LEN];
		unsigned interval_ms;
		Accuracy accuracy;
		uint64_t seen_ms;
		bool     used;
	};

	uint64_t const timeout_ms;

	Entry _entries[MAX_CLIENTS] { };

	Demand(uint64_t timeout_ms) : timeout_ms(timeout_ms) { }

	bool _live(Entry const &e, uint64_t now_ms) const {
		return e.used && now_ms - e.seen_ms < timeout_ms; }

	void request(char const *client, unsigned interval_ms, Accuracy accuracy,
	             uint64_t now_ms)
	{
		/* the client's entry, else a free or expired one, else the oldest */
		Entry *e = nullptr;
		for (Entry &x : _entries)
			if (x.used && strncmp(x.client, client, NAME_LEN - 1) == 0)
				e = &x;
		for (Entry &x : _entries)
			if (!e && !_live(x, now_ms))
				e = &x;
		if (!e) {
			e = &_entries[0];
			for (Entry &x : _entries)
				if (x.seen_ms < e->seen_ms) e = &x;
		}

		unsigned i = 0;
		for (; i < NAME_LEN - 1 && client[i]; i++)
			e->client[i] = client[i];
		e->client[i] = 0;
		e->interval_ms = interval_ms < unsigned(MIN_INTERVAL_MS) ? unsigned(MIN_INTERVAL_MS) : interval_ms;
		e->accuracy    = accuracy;
		e->seen_ms     = now_ms;
		e->used        = true;
	}

	Merged merged(uint64_t now_ms) const
	{
		Merged m { Accuracy::NONE, 0, 0 };
		for (Entry const &e : _entries) {
			if (!_live(e, now_ms)) continue;
			m.clients++;
			if (e.accuracy > m.accuracy) m.accuracy = e.accuracy;
			if (!m.interval_ms || e.interval_ms < m.interval_ms)
				m.interval_ms = e.interval_ms;
		}
		return m;
	}
};

#endif /* _INCLUDE__LOCATION__DEMAND_H_ */
