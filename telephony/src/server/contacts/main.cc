/*
 * \brief  Contacts service: owns the contacts, reports them
 * \author Ivan Loskutov
 * \date   2026-10-01
 *
 * The contacts are kept in 'Contacts_store' and in the file
 * 'contacts/store' of the service's VFS ('Store_file': written as a new
 * file and renamed, a file that does not parse is kept as '.bad').
 *
 * They are reported as "contacts", in the format of the store, with the
 * 'seq' of the last request and its 'result' (ok, invalid, full,
 * unknown). Changes come as ROM "contacts_request" ('contacts/rom.h'):
 *
 *   contacts_request | seq: 8 | action: add | name: Bob | label: mobile
 *                    | number: +41760000002
 *   contacts_request | seq: 9 | action: remove | id: 1
 *
 * Who gets the report may list the contacts and look numbers up, who
 * gets a route to the request ROM may change them: the scenario decides
 * by its routes. The request in the ROM at the start counts as handled,
 * so a restart repeats nothing.
 */

/*
 * SPDX-License-Identifier: MIT
 */

/* Genode includes */
#include <base/component.h>
#include <base/attached_rom_dataspace.h>
#include <base/heap.h>
#include <os/reporter.h>
#include <os/vfs.h>

/* smartphone includes */
#include <store_file.h>
#include <request_tracker.h>

/* contacts includes */
#include <contacts/store.h>

namespace Contacts {

	using namespace Genode;

	struct Main;
}


struct Contacts::Main
{
	Env &_env;

	Heap _heap { _env.ram(), _env.rm() };

	Attached_rom_dataspace _config  { _env, "config" };
	Attached_rom_dataspace _request { _env, "contacts_request" };

	Root_directory _root_dir = _config.node().with_sub_node("vfs",
		[&] (Node const &vfs) -> Root_directory { return { _env, _heap, vfs }; },
		[&] () -> Root_directory {
			warning("no vfs configured, the contacts are not persistent");
			return { _env, _heap, Node() }; });

	Contacts_store _store { };

	Expanding_reporter _reporter { _env, "contacts", "contacts" };

	Telephony::Request_tracker _requests { };

	Result _result = Result::OK;   /* of the last request */

	static constexpr char const *STORE_PATH = "contacts/store";

	/* MAX_CONTACTS with MAX_NUMBERS each stay below 200 KiB */
	static constexpr size_t STORE_MAX = 256*1024;

	/* written as a new file and renamed, a file that does not parse is kept aside */
	Telephony::Store_file _store_file { _root_dir, _heap, STORE_PATH,
	                                           "contacts", STORE_MAX };

	/* a failed write is logged, the next change tries again */
	void _save()
	{
		static char buf[STORE_MAX];
		Generator::generate(Byte_range_ptr(buf, sizeof(buf)), "contacts",
			[&] (Generator &g) { _store.gen_store(g); }
		).with_result(
			[&] (size_t used) { _store_file.save(Const_byte_range_ptr(buf, used)); },
			[&] (Buffer_error) { warning("contacts exceed ", STORE_MAX, " bytes"); });
	}

	void _load()
	{
		using Load = Telephony::Store_file::Load;

		switch (_store_file.load([&] (Node const &store) { _store.load(store); })) {
		case Load::LOADED: break;
		case Load::NONE:   log("no stored contacts yet");               break;
		case Load::BAD:    warning("starting without stored contacts"); break;
		}
	}

	static char const *_result_name(Result r)
	{
		switch (r) {
		case Result::OK:      return "ok";
		case Result::DENIED:  return "denied";
		case Result::INVALID: return "invalid";
		case Result::FULL:    return "full";
		case Result::UNKNOWN: return "unknown";
		}
		return "unknown";
	}

	void _report()
	{
		_reporter.generate([&] (Generator &g) {
			_store.gen_store(g);
			g.attribute("seq",    _requests.last_seq());
			g.attribute("result", _result_name(_result)); });
	}

	Result _apply(Node const &request)
	{
		using Action = String<16>;
		Action const action = request.attribute_value("action", Action());
		Id     const id { request.attribute_value("id", 0u) };

		if (action == "add") {
			Name   const name   = request.attribute_value("name",   Name());
			Label  const label  = request.attribute_value("label",  Label());
			Number const number = request.attribute_value("number", Number());

			if (number.length() > 1 && !Contacts_store::valid_number(number))
				return Result::INVALID;

			Added const added = _store.add(name);
			if (added.result != Result::OK || number.length() <= 1)
				return added.result;
			return _store.add_number(added.id, label, number);
		}
		if (action == "rename")
			return _store.rename(id, request.attribute_value("name", Name()));
		if (action == "remove")
			return _store.remove(id);
		if (action == "add_number")
			return _store.add_number(id, request.attribute_value("label",  Label()),
			                             request.attribute_value("number", Number()));
		if (action == "remove_number")
			return _store.remove_number(id, request.attribute_value("index", 0u));

		warning("unknown contacts request '", action, "'");
		return Result::INVALID;
	}

	void _handle_request()
	{
		_request.update();
		Node const &request = _request.node();
		if (!_requests.fresh(request))
			return;

		unsigned const generation = _store.generation();
		_result = _apply(request);
		if (_result != Result::OK)
			warning("contacts request ", _requests.last_seq(), ": ", _result_name(_result));

		if (_store.generation() != generation)
			_save();
		_report();
	}

	Signal_handler<Main> _request_handler {
		_env.ep(), *this, &Main::_handle_request };

	Main(Env &env) : _env(env)
	{
		_load();

		/* what was requested before the start was handled then */
		_requests.fresh(_request.node());
		_request.sigh(_request_handler);
		_report();

		log("contacts_service started, ", _store.count(), " contacts");
	}
};


void Component::construct(Genode::Env &env)
{
	static Contacts::Main main(env);
}
