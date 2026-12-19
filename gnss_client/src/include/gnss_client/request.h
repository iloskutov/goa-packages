/*
 * \brief  Request of positions from the GNSS of MüesliOS
 * \date   2026-12-17
 *
 * Superseded by location_client/request.h: the location service of the
 * pkg location counts these requests as one client of accuracy 'high'.
 *
 * GNSS runs on demand: gnss_nmea of the pkg location starts gpsd's job
 * with the first request on the channel 'gnss_request' and stops it a
 * while (its 'idle_timeout_s', 60 s by default) after the last one. A
 * client keeps a 'Gnss::Request' while it needs positions, e.g. while its
 * view is visible, and reads them from the ROM 'gnss_state':
 *
 *   Genode::Constructible<Gnss::Request> _gnss { };
 *   ...
 *   _gnss.construct(env);    positions needed
 *   _gnss.destruct();        no longer needed, GNSS stops after the timeout
 *
 * The object reports 'gnss_request | seq: <n>' at once and every 30 s.
 * There is no release: another client may still need positions, the
 * requests of all clients go to the one channel.
 *
 * The pkg of the client requires the channel ('report | name:
 * gnss_request'), 'lf depot install' routes it to the system's report
 * server.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _INCLUDE__GNSS_CLIENT__REQUEST_H_
#define _INCLUDE__GNSS_CLIENT__REQUEST_H_

#include <os/reporter.h>
#include <timer_session/connection.h>

namespace Gnss { struct Request; }


struct Gnss::Request : Genode::Noncopyable
{
	enum { INTERVAL_S = 30 };

	Genode::Expanding_reporter _reporter;

	Timer::Connection _timer;

	Genode::Signal_handler<Request> _handler;

	unsigned _seq = 0;

	void _submit()
	{
		_reporter.generate([&] (Genode::Generator &g) {
			g.attribute("seq", ++_seq); });
	}

	Request(Genode::Env &env)
	:
		_reporter(env, "gnss_request", "gnss_request"),
		_timer(env),
		_handler(env.ep(), *this, &Request::_submit)
	{
		_timer.sigh(_handler);
		_timer.trigger_periodic(INTERVAL_S*1000*1000);
		_submit();
	}
};

#endif /* _INCLUDE__GNSS_CLIENT__REQUEST_H_ */
