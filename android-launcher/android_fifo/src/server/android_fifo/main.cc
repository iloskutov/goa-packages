/*
 * \brief  Broker of the fifos between Android processes
 *
 * Hands each fifo's ring (android_fifo/ring.h) to the sessions that open
 * it and counts their ends in the ring's header. The data never passes
 * here: a session calls only to open, to close, and to wake the other
 * side, which a side does only when that side waits.
 *
 * The fifo is the last element of the session label: a fifo is shared by
 * all clients of this server that name it. Its data lives as long as a
 * session of it does.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <android_fifo_session/android_fifo_session.h>
#include <base/attached_ram_dataspace.h>
#include <base/component.h>
#include <base/heap.h>
#include <base/session_object.h>
#include <root/component.h>
#include <util/arg_string.h>
#include <util/list.h>

namespace Android_fifo_server {

	using namespace Genode;
	using Android_fifo_session::Session;
	using Name = String<64>;

	struct Fifo;
	class  Session_component;
	class  Root;
	struct Main;
}


struct Android_fifo_server::Fifo : List<Fifo>::Element, Noncopyable
{
	Name const             name;
	Attached_ram_dataspace ds;
	Android_fifo::Ring     ring { ds.local_addr<void>(), ds.size() };

	unsigned readers = 0, writers = 0, sessions = 0;

	Fifo(Env &env, Name const &name)
	: name(name), ds(env.ram(), env.rm(), Android_fifo::DS_SIZE)
	{
		ring.reset();
	}
};


class Android_fifo_server::Session_component : public Session_object<Session>
{
	private:

		List_element<Session_component> _le { this };

		Fifo                     &_fifo;
		List<List_element<Session_component>>  &_sessions;
		unsigned const            _end;
		Signal_context_capability _sigh { };

		void _ends_changed()
		{
			_fifo.ring.ends(_fifo.readers, _fifo.writers);
			_signal_others();
		}

		void _signal_others()
		{
			for (List_element<Session_component> *e = _sessions.first(); e; e = e->next()) {
				Session_component &s = *e->object();
				if (&s != this && &s._fifo == &_fifo && s._sigh.valid())
					Signal_transmitter(s._sigh).submit();
			}
		}

	public:

		Session_component(Env &env, Resources const &res, Label const &label,
		                  Fifo &fifo, unsigned end, List<List_element<Session_component>> &sessions)
		:
			Session_object(env.ep(), res, label),
			_fifo(fifo), _sessions(sessions), _end(end)
		{
			_fifo.sessions++;
			if (_end & Session::READER) _fifo.readers++;
			if (_end & Session::WRITER) _fifo.writers++;
			_sessions.insert(&_le);
			_ends_changed();
		}

		~Session_component()
		{
			_sessions.remove(&_le);
			_fifo.sessions--;
			if (_end & Session::READER) _fifo.readers--;
			if (_end & Session::WRITER) _fifo.writers--;
			if ((_end & Session::READER) && !_fifo.readers) _fifo.ring.discard();
			_ends_changed();
		}

		Fifo &fifo() { return _fifo; }

		Dataspace_capability dataspace() override { return _fifo.ds.cap(); }

		void sigh(Signal_context_capability sigh) override { _sigh = sigh; }

		void wake() override { _signal_others(); }
};


class Android_fifo_server::Root : public Root_component<Session_component>
{
	private:

		Env                     &_env;
		Heap                     _heap { _env.ram(), _env.rm() };
		List<Fifo>               _fifos { };
		List<List_element<Session_component>>  _sessions { };

		Fifo *_lookup(Name const &name)
		{
			for (Fifo *f = _fifos.first(); f; f = f->next())
				if (f->name == name) return f;
			return nullptr;
		}

	protected:

		Create_result _create_session(char const *args) override
		{
			Session_label const label = session_label_from_args(args);
			Name const name = label.last_element();
			unsigned const end = unsigned(Arg_string::find_arg(args, "end").ulong_value(0));

			if (name == "" || !end || end > (Session::READER | Session::WRITER)) {
				warning("android_fifo: '", label, "' end ", end, " denied");
				return Session_error::DENIED;
			}

			Fifo *fifo = _lookup(name);
			if (!fifo) {
				try { fifo = new (_heap) Fifo(_env, name); }
				catch (...) {
					error("android_fifo: no RAM for the fifo '", name, "'");
					return Session_error::DENIED;
				}
				_fifos.insert(fifo);
			}

			Session_component *s = nullptr;
			try {
				s = new (md_alloc())
					Session_component(_env, session_resources_from_args(args),
					                  label, *fifo, end, _sessions);
			} catch (...) { }

			if (!s) {
				if (!fifo->sessions) { _fifos.remove(fifo); Genode::destroy(_heap, fifo); }
				return Session_error::INSUFFICIENT_RAM;
			}
			return *s;
		}

		void _destroy_session(Session_component &s) override
		{
			Fifo &fifo = s.fifo();
			Root_component<Session_component>::_destroy_session(s);
			if (!fifo.sessions) {
				_fifos.remove(&fifo);
				Genode::destroy(_heap, &fifo);
			}
		}

	public:

		Root(Env &env, Allocator &md_alloc)
		: Root_component<Session_component>(env.ep(), md_alloc), _env(env) { }
};


struct Android_fifo_server::Main
{
	Env        &env;
	Sliced_heap sliced_heap { env.ram(), env.rm() };
	Root        root { env, sliced_heap };

	Main(Env &env) : env(env) { env.parent().announce(env.ep().manage(root)); }
};


void Component::construct(Genode::Env &env) { static Android_fifo_server::Main main(env); }
