/*
 * \brief  The contacts of 'contacts_service' for its clients
 * \author Ivan Loskutov
 * \date   2026-11-15
 *
 * 'contacts_service' reports the contacts as "contacts", in the format of
 * its store ('contacts/store.h') with the outcome of the last request:
 *
 *   contacts | next_id: 4 | seq: 7 | result: ok
 *   + contact | id: 1 | name: Alice
 *     + number | label: mobile | value: +41760000001
 *
 * 'Contacts::Rom' takes this report as ROM "contacts" and answers from a
 * copy of the store: a client that gets the ROM may list the contacts and
 * look numbers up. 'Contacts::Requests' changes the contacts through the
 * report "contacts_request", the ROM of the same name of the service; who
 * may change the contacts is decided by who gets that route:
 *
 *   contacts_request | seq: 8 | action: add | name: Bob | label: mobile
 *                    | number: +41760000002
 *   contacts_request | seq: 9 | action: remove | id: 1
 *
 * The client increments 'seq' with every request, beyond the last one the
 * service reports, so a restarted client goes on where it left off.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _INCLUDE__CONTACTS__ROM_H_
#define _INCLUDE__CONTACTS__ROM_H_

/* Genode includes */
#include <base/attached_rom_dataspace.h>
#include <base/signal.h>
#include <os/reporter.h>

/* contacts includes */
#include <contacts/store.h>

namespace Contacts {
	struct Rom;
	struct Requests;
}


struct Contacts::Rom
{
	Genode::Attached_rom_dataspace _rom;

	Contacts_store _store { };

	Genode::Signal_context_capability _sigh { };

	void _handle()
	{
		_rom.update();
		_store.load(_rom.node());
		if (_sigh.valid())
			Genode::Signal_transmitter(_sigh).submit();
	}

	Genode::Signal_handler<Rom> _handler;

	Rom(Genode::Env &env)
	:
		_rom(env, "contacts"), _handler(env.ep(), *this, &Rom::_handle)
	{
		_rom.sigh(_handler);
		_store.load(_rom.node());
	}

	/**
	 * Install the handler of the signal sent when the contacts changed
	 */
	void sigh(Genode::Signal_context_capability sigh) { _sigh = sigh; }

	/**
	 * Number that increases with every change of the contacts
	 */
	unsigned generation() const { return _store.generation(); }

	/**
	 * Find the contact a number belongs to ('Contacts_store::lookup')
	 */
	Lookup lookup(Number const &number) const { return _store.lookup(number); }

	unsigned count() const { return _store.count(); }

	/**
	 * Contact at 'index' of the list sorted by name
	 */
	Contact contact(unsigned index) const { return _store.contact(index); }

	/**
	 * Number at 'index' of a contact
	 */
	Phone number(Id id, unsigned index) const { return _store.number(id, index); }

	/**
	 * 'seq' of the last request the service handled
	 */
	unsigned seq() const { return _rom.node().attribute_value("seq", 0u); }
};


struct Contacts::Requests
{
	Rom &_contacts;

	Genode::Expanding_reporter _reporter;

	unsigned _seq = 0;

	Requests(Genode::Env &env, Rom &contacts)
	:
		_contacts(contacts), _reporter(env, "contacts_request", "contacts_request")
	{ }

	void _request(char const *action, auto const &fn)
	{
		_seq = Genode::max(_seq, _contacts.seq()) + 1;
		_reporter.generate([&] (Genode::Generator &g) {
			g.attribute("seq",    _seq);
			g.attribute("action", action);
			fn(g); });
	}

	/**
	 * Add a contact, with a first number unless 'number' is empty
	 */
	void add(Name const &name, Label const &label, Number const &number)
	{
		_request("add", [&] (Genode::Generator &g) {
			g.attribute("name", name);
			if (number.length() > 1) {
				g.attribute("label",  label);
				g.attribute("number", number);
			} });
	}

	void remove(Id id)
	{
		_request("remove", [&] (Genode::Generator &g) {
			g.attribute("id", id.value); });
	}
};

#endif /* _INCLUDE__CONTACTS__ROM_H_ */
