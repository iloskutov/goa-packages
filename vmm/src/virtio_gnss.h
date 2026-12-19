/*
 * \brief  Positions of the location service as NMEA on a virtio-console port
 * \author Ivan Loskutov
 * \date   2026-12-19
 *
 * A virtio console with the feature MULTIPORT and the one port
 * 'gnss.nmea'. While the guest has the port open, the device requests
 * positions on the channel 'location_request' and passes each report of
 * the channel 'location' to the guest as the NMEA sentences GGA and RMC.
 */

/*
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _VIRTIO_GNSS_H_
#define _VIRTIO_GNSS_H_

#include <base/attached_rom_dataspace.h>
#include <os/reporter.h>
#include <timer_session/connection.h>

#include <virtio_device.h>

/* libc includes */
#include <stdio.h>
#include <stdlib.h>

namespace Vmm { class Virtio_gnss; }


class Vmm::Virtio_gnss : public Virtio_device<Virtio_split_queue, 4>
{
	private:

		/* queues of port 0 and of the control messages (MULTIPORT) */
		enum Queue_id { RX, TX, CONTROL_RX, CONTROL_TX };

		enum { DEVICE_ID = 0x3, FEATURE_MULTIPORT = 1 };

		enum Event : uint16_t {
			DEVICE_READY = 0, PORT_ADD = 1, PORT_READY = 3,
			PORT_OPEN = 6, PORT_NAME = 7 };

		static constexpr char const *PORT_NAME_VALUE = "gnss.nmea";

		/* the service keeps a request for 60 s, renewed every 30 s */
		enum { REQUEST_PERIOD_US = 30*1000*1000, INTERVAL_MS = 1000 };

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

		/* the sentences of the newest fix, not yet taken by the guest */
		char   _nmea[256] { };
		size_t _nmea_len = 0;

		Attached_rom_dataspace _location;
		Expanding_reporter     _request;
		Timer::Connection      _timer;
		unsigned               _seq = 0;

		Cpu::Signal_handler<Virtio_gnss> _location_handler;
		Cpu::Signal_handler<Virtio_gnss> _request_handler;

		void _queue_control(uint16_t event, uint16_t value)
		{
			if (_control_count == sizeof(_control)/sizeof(_control[0])) {
				warning("gnss: control message dropped");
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
				size_t const name_len = (c.event == PORT_NAME) ? strlen(PORT_NAME_VALUE) : 0;
				if (data.num_bytes < sizeof(c) + name_len) return 0;

				memcpy(data.start, &c, sizeof(c));
				memcpy(data.start + sizeof(c), PORT_NAME_VALUE, name_len);

				for (unsigned i = 1; i < _control_count; i++)
					_control[i - 1] = _control[i];
				_control_count--;

				return sizeof(c) + name_len;
			};

			if (_queue[CONTROL_RX]->notify(write))
				_buffer_notification();
		}

		void _send_nmea()
		{
			if (!_nmea_len || !_guest_open || !_queue[RX].constructed())
				return;

			auto write = [&] (Byte_range_ptr const &data) -> size_t
			{
				if (!_nmea_len || data.num_bytes < _nmea_len) return 0;

				memcpy(data.start, _nmea, _nmea_len);
				size_t const n = _nmea_len;
				_nmea_len = 0;
				return n;
			};

			if (_queue[RX]->notify(write))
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
				_nmea_len   = 0;
				/* request at once on open, stop renewing on close */
				Signal_transmitter(_request_handler).submit();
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
			case TX:
			{
				/* nothing of the guest is used */
				auto read = [&] (Byte_range_ptr const &data) { return data.num_bytes; };
				if (_queue[TX]->notify(read))
					_buffer_notification();
				return;
			}
			case CONTROL_RX: _send_control(); return;
			case RX:         _send_nmea();    return;
			}
		}

		void _handle_request()
		{
			Genode::Mutex::Guard guard(_mutex);

			if (!_guest_open)
				return;

			_request.generate([&] (Generator &g) {
				g.attribute("seq",         ++_seq);
				g.attribute("client",      "vmm");
				g.attribute("interval_ms", unsigned(INTERVAL_MS));
				g.attribute("accuracy",    "high");
			});
			_timer.trigger_once(REQUEST_PERIOD_US);
		}

		/* 'value' in degrees as NMEA's (d)ddmm.mmmmm and the hemisphere */
		static void _nmea_angle(char *buf, size_t len, double value,
		                        unsigned deg_digits, char pos, char neg)
		{
			char const hemi = value < 0 ? neg : pos;
			if (value < 0) value = -value;
			unsigned const deg = unsigned(value);
			double   const min = (value - deg)*60;
			snprintf(buf, len, "%0*u%08.5f,%c", deg_digits, deg, min, hemi);
		}

		static void _append_sentence(char *buf, size_t len, size_t &used, char const *body)
		{
			uint8_t sum = 0;
			for (char const *c = body; *c; c++) sum ^= uint8_t(*c);
			int const n = snprintf(buf + used, len - used, "$%s*%02X\r\n", body, sum);
			if (n > 0 && used + size_t(n) < len) used += size_t(n);
		}

		void _handle_location()
		{
			Genode::Mutex::Guard guard(_mutex);

			_location.update();
			if (!_guest_open)
				return;

			Node const node = _location.node();
			if (!node.has_type("location") || !node.has_attribute("latitude")
			 || !node.has_attribute("longitude"))
				return;

			using Value = String<32>;
			auto number = [&] (char const *attr) {
				return strtod(node.attribute_value(attr, Value()).string(), nullptr); };

			/* utc: YYYY-MM-DD HH:MM:SS */
			String<24> const utc = node.attribute_value("utc", String<24>());
			if (utc.length() < 20) return;
			char const *u = utc.string();
			char time[16], date[8];
			snprintf(time, sizeof(time), "%.2s%.2s%.2s.00", u + 11, u + 14, u + 17);
			snprintf(date, sizeof(date), "%.2s%.2s%.2s", u + 8, u + 5, u + 2);

			char lat[24], lon[24];
			_nmea_angle(lat, sizeof(lat), number("latitude"),  2, 'N', 'S');
			_nmea_angle(lon, sizeof(lon), number("longitude"), 3, 'E', 'W');

			/* GNSS: 1, a position of the cells: 6 (estimated) */
			bool const gnss = node.attribute_value("source", Value()) == "gnss";

			/* the guest takes the accuracy as 5 m x HDOP, none if empty */
			double const accuracy_m = number("accuracy_m");
			char hdop[16] = "";
			if (node.has_attribute("accuracy_m") && accuracy_m >= 0.5)
				snprintf(hdop, sizeof(hdop), "%.1f", accuracy_m/5);

			/* above sea level, and sea level above the ellipsoid */
			char alt[16] = "", separation[16] = "";
			char speed[16] = "", course[16] = "";
			if (node.has_attribute("altitude_m"))
				snprintf(alt, sizeof(alt), "%.1f", number("altitude_m"));
			if (node.has_attribute("geoid_separation_m"))
				snprintf(separation, sizeof(separation), "%.1f", number("geoid_separation_m"));
			if (node.has_attribute("speed_mps"))
				snprintf(speed, sizeof(speed), "%.2f", number("speed_mps")/0.514444);
			if (node.has_attribute("bearing_deg"))
				snprintf(course, sizeof(course), "%.1f", number("bearing_deg"));

			/* GGA first: the guest takes HDOP and altitude to the RMC of its time */
			char body[160];
			size_t used = 0;
			snprintf(body, sizeof(body), "GPGGA,%s,%s,%s,%u,08,%s,%s,M,%s,M,,",
			         time, lat, lon, gnss ? 1u : 6u, hdop, alt,
			         separation);
			_append_sentence(_nmea, sizeof(_nmea), used, body);
			snprintf(body, sizeof(body), "GPRMC,%s,A,%s,%s,%s,%s,%s,,,%c",
			         time, lat, lon, speed, course, date, gnss ? 'A' : 'E');
			_append_sentence(_nmea, sizeof(_nmea), used, body);

			_nmea_len = used;
			_send_nmea();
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

			Config_area(Virtio_gnss &device)
			: Mmio_register("GnssConfigArea", Mmio_register::RW, 0x100, 12,
			                device.registers()) { }
		} _config_area { *this };

	public:

		Virtio_gnss(const char * const  name,
		            const uint64_t      addr,
		            const uint64_t      size,
		            unsigned            irq,
		            Cpu                &cpu,
		            Mmio_bus           &bus,
		            Ram                &ram,
		            Virtio_device_list &list,
		            Genode::Env        &env)
		:
			Virtio_device<Virtio_split_queue, 4>(name, addr, size, irq,
			                                     cpu, bus, ram, list, DEVICE_ID),
			_location(env, "location"),
			_request(env, "location_request", "location_request"),
			_timer(env),
			_location_handler(cpu, env.ep(), *this, &Virtio_gnss::_handle_location),
			_request_handler (cpu, env.ep(), *this, &Virtio_gnss::_handle_request)
		{
			_dev_feature.set(1u << FEATURE_MULTIPORT);  /* bits 0...31 selected */

			_location.sigh(_location_handler);
			_timer.sigh(_request_handler);
		}
};

#endif /* _VIRTIO_GNSS_H_ */
