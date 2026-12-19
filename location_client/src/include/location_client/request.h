/*
 * \brief  Request of positions from the location service of MüesliOS
 * \date   2026-12-19
 *
 * The service 'location' (pkg location) reports the position of the
 * phone as the ROM 'location' while clients request it on the channel
 * 'location_request'. A client keeps a 'Location::Request' while it needs
 * positions, e.g. while its view is visible:
 *
 *   Genode::Constructible<Location::Request> _location { };
 *   ...
 *   _location.construct(env, "maps", 1000, Location::Request::HIGH);
 *   _location.destruct();    no longer needed, the sources stop after
 *                            the service's timeout
 *
 * The object reports 'location_request | seq: <n> | client: <name> |
 * interval_ms: <ms> | accuracy: <high|balanced|low>' at once and every
 * 30 s. 'client' tells the requests of the clients apart: they all go to
 * the one channel. 'high' runs GNSS, 'balanced' and 'low' the cells of
 * the modem only. The service serves the shortest interval and the
 * highest accuracy of all clients.
 *
 * The pkg of the client requires both channels:
 *
 *   + requires
 *     + report | name: location_request
 *     + rom    | label: location
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _INCLUDE__LOCATION_CLIENT__REQUEST_H_
#define _INCLUDE__LOCATION_CLIENT__REQUEST_H_

#include <os/reporter.h>
#include <timer_session/connection.h>

namespace Location { struct Request; }


struct Location::Request : Genode::Noncopyable
{
	enum { INTERVAL_S = 30 };

	enum Accuracy { LOW, BALANCED, HIGH };

	using Name = Genode::String<32>;

	Name     const _client;
	unsigned const _interval_ms;
	Accuracy const _accuracy;

	Genode::Expanding_reporter _reporter;

	Timer::Connection _timer;

	Genode::Signal_handler<Request> _handler;

	unsigned _seq = 0;

	static char const *_name(Accuracy a)
	{
		switch (a) {
		case HIGH:     return "high";
		case LOW:      return "low";
		case BALANCED: break;
		}
		return "balanced";
	}

	void _submit()
	{
		_reporter.generate([&] (Genode::Generator &g) {
			g.attribute("seq",         ++_seq);
			g.attribute("client",      _client);
			g.attribute("interval_ms", _interval_ms);
			g.attribute("accuracy",    _name(_accuracy));
		});
	}

	Request(Genode::Env &env, Name const &client, unsigned interval_ms,
	        Accuracy accuracy)
	:
		_client(client), _interval_ms(interval_ms), _accuracy(accuracy),
		_reporter(env, "location_request", "location_request"),
		_timer(env),
		_handler(env.ep(), *this, &Request::_submit)
	{
		_timer.sigh(_handler);
		_timer.trigger_periodic(INTERVAL_S*1000*1000);
		_submit();
	}
};

#endif /* _INCLUDE__LOCATION_CLIENT__REQUEST_H_ */
