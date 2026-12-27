/*
 * \brief  Port of a virtio console connected to a Terminal session
 * \author Ivan Loskutov
 * \date   2026-12-27
 *
 * The name of the device is the name of the port and the label of the
 * session. The session exists while the guest has the port open, so its
 * server learns from the end of the session that the guest is gone. The
 * bytes pass unchanged in both directions. What the guest has no buffers
 * for stays at the server.
 */

/*
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _VIRTIO_TERMINAL_PORT_H_
#define _VIRTIO_TERMINAL_PORT_H_

#include <terminal_session/connection.h>

#include <virtio_port.h>

namespace Vmm { class Virtio_terminal_port; }


class Vmm::Virtio_terminal_port : public Virtio_port
{
	private:

		Env &_env;

		String<64> const _label;

		Constructible<Terminal::Connection> _terminal { };

		bool _reopened = false;

		Cpu::Signal_handler<Virtio_terminal_port> _open_handler;
		Cpu::Signal_handler<Virtio_terminal_port> _avail_handler;

		/* the sessions are opened and closed at the device entrypoint */
		void _handle_open()
		{
			Genode::Mutex::Guard guard(_mutex);

			if (!_open() || _reopened) _terminal.destruct();
			_reopened = false;

			if (!_open() || _terminal.constructed()) return;

			_terminal.construct(_env, _label);
			_terminal->read_avail_sigh(_avail_handler);

			/* what came before the session */
			_receive();
			_send();
		}

		void _handle_avail()
		{
			Genode::Mutex::Guard guard(_mutex);
			_send();
		}


		/*****************
		 ** Virtio_port **
		 *****************/

		void _port_open_changed() override
		{
			if (_open()) _reopened = true;
			Signal_transmitter(_open_handler).submit();
		}

		size_t _to_guest(Byte_range_ptr const &data) override
		{
			if (_reopened || !_terminal.constructed()) return 0;
			return _terminal->read(data.start, data.num_bytes);
		}

		bool _from_guest(Byte_range_ptr const &data) override
		{
			/* a closed port has no reader, an opened one waits for the session */
			if (!_open()) return true;
			if (_reopened || !_terminal.constructed()) return false;

			_terminal->write(data.start, data.num_bytes);
			return true;
		}

	public:

		Virtio_terminal_port(const char * const  name,
		                     const uint64_t      addr,
		                     const uint64_t      size,
		                     unsigned            irq,
		                     Cpu                &cpu,
		                     Mmio_bus           &bus,
		                     Ram                &ram,
		                     Virtio_device_list &list,
		                     Genode::Env        &env)
		:
			Virtio_port(name, name, addr, size, irq, cpu, bus, ram, list),
			_env(env), _label(name),
			_open_handler (cpu, env.ep(), *this, &Virtio_terminal_port::_handle_open),
			_avail_handler(cpu, env.ep(), *this, &Virtio_terminal_port::_handle_avail)
		{ }
};

#endif /* _VIRTIO_TERMINAL_PORT_H_ */
