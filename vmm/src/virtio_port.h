/*
 * \brief  Virtio console with one named port
 * \author Ivan Loskutov
 * \date   2026-12-27
 *
 * A virtio console with the feature MULTIPORT and the one port of the name
 * 'port_name', /dev/virtio-ports/<port_name> in a Linux guest. The derived
 * device gives and takes the data of the port.
 */

/*
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _VIRTIO_PORT_H_
#define _VIRTIO_PORT_H_

#include <virtio_device.h>

namespace Vmm { class Virtio_port; }


class Vmm::Virtio_port : public Virtio_device<Virtio_split_queue, 4>
{
	private:

		/* queues of port 0 and of the control messages (MULTIPORT) */
		enum Queue_id { RX, TX, CONTROL_RX, CONTROL_TX };

		enum { DEVICE_ID = 0x3, FEATURE_MULTIPORT = 1 };

		enum Event : uint16_t {
			DEVICE_READY = 0, PORT_ADD = 1, PORT_READY = 3,
			PORT_OPEN = 6, PORT_NAME = 7 };

		using Port_name = String<64>;

		Port_name const _port_name;

		struct Control
		{
			uint32_t id;
			uint16_t event;
			uint16_t value;
		} __attribute__((packed));

		/* control messages to the guest, sent as it posts buffers */
		Control  _control[4] { };
		unsigned _control_count = 0;

		bool _guest_open = false;

		void _queue_control(uint16_t event, uint16_t value)
		{
			if (_control_count == sizeof(_control)/sizeof(_control[0])) {
				warning("port ", _port_name, ": control message dropped");
				return;
			}
			_control[_control_count++] = { .id = 0, .event = event, .value = value };
		}

		void _send_control()
		{
			if (!_control_count || !_queue[CONTROL_RX].constructed())
				return;

			auto write = [&] (Byte_range_ptr const &data) -> size_t
			{
				if (!_control_count) return 0;

				Control const c = _control[0];
				size_t const name_len = (c.event == PORT_NAME) ? _port_name.length() - 1 : 0;
				if (data.num_bytes < sizeof(c) + name_len) return 0;

				memcpy(data.start, &c, sizeof(c));
				memcpy(data.start + sizeof(c), _port_name.string(), name_len);

				for (unsigned i = 1; i < _control_count; i++)
					_control[i - 1] = _control[i];
				_control_count--;

				return sizeof(c) + name_len;
			};

			if (_queue[CONTROL_RX]->notify(write))
				_buffer_notification();
		}

		void _handle_control(Control const &c)
		{
			switch (c.event) {
			case DEVICE_READY:
				if (c.value) _queue_control(PORT_ADD, 0);
				break;
			case PORT_READY:
				if (!c.value) break;
				_queue_control(PORT_NAME, 0);
				_queue_control(PORT_OPEN, 1);  /* the device is connected */
				break;
			case PORT_OPEN:
			{
				bool const open = c.value;
				if (open == _guest_open) break;
				_guest_open = open;
				_port_open_changed();
				break;
			}
			default: break;
			}
		}

		void _notify(unsigned idx) override
		{
			switch (idx) {
			case CONTROL_TX:
			{
				auto read = [&] (Byte_range_ptr const &data) -> size_t
				{
					Control c { };
					if (data.num_bytes >= sizeof(c)) {
						memcpy(&c, data.start, sizeof(c));
						/* DEVICE_READY comes with the id of no port */
						if (c.id == 0 || c.event == DEVICE_READY)
							_handle_control(c);
					}
					return data.num_bytes;
				};
				if (_queue[CONTROL_TX]->notify(read))
					_buffer_notification();
				_send_control();
				return;
			}
			case TX:         _receive();      return;
			case CONTROL_RX: _send_control(); return;
			case RX:         _send();         return;
			}
		}

		/* cols, rows, max_nr_ports, emerg_wr */
		struct Config_area : Mmio_register
		{
			Register read(Address_range &range, Cpu &) override
			{
				switch (range.start()) {
				case 4:  return 1; /* max_nr_ports */
				default: return 0;
				}
			}

			void write(Address_range &, Cpu &, Register) override { }

			Config_area(Virtio_port &device)
			: Mmio_register("PortConfigArea", Mmio_register::RW, 0x100, 12,
			                device.registers()) { }
		} _config_area { *this };

	protected:

		/*
		 * The interface of the derived device, called with '_mutex' held
		 */

		/* the guest opened or closed the port */
		virtual void _port_open_changed() = 0;

		/* fill a buffer of the guest, return the used length, 0: no data */
		virtual size_t _to_guest(Byte_range_ptr const &) = 0;

		/* data of the guest, return false to leave it in the queue */
		virtual bool _from_guest(Byte_range_ptr const &) = 0;

		bool _open() const { return _guest_open; }

		/* pass data to the guest, as long as '_to_guest' has some */
		void _send()
		{
			if (!_guest_open || !_queue[RX].constructed())
				return;

			auto write = [&] (Byte_range_ptr const &data) { return _to_guest(data); };

			if (_queue[RX]->notify(write))
				_buffer_notification();
		}

		/* take the data of the guest, as long as '_from_guest' does */
		void _receive()
		{
			if (!_queue[TX].constructed())
				return;

			auto read = [&] (Byte_range_ptr const &data) -> size_t {
				return _from_guest(data) ? data.num_bytes : 0; };

			if (_queue[TX]->notify(read))
				_buffer_notification();
		}

	public:

		Virtio_port(char const         *port_name,
		            const char * const  name,
		            const uint64_t      addr,
		            const uint64_t      size,
		            unsigned            irq,
		            Cpu                &cpu,
		            Mmio_bus           &bus,
		            Ram                &ram,
		            Virtio_device_list &list)
		:
			Virtio_device<Virtio_split_queue, 4>(name, addr, size, irq,
			                                     cpu, bus, ram, list, DEVICE_ID),
			_port_name(port_name)
		{
			_dev_feature.set(1u << FEATURE_MULTIPORT);  /* bits 0...31 selected */
		}
};

#endif /* _VIRTIO_PORT_H_ */
