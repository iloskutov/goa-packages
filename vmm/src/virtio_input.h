/*
 * \brief  Virtio Input implementation
 * \author Stefan Kalkowski
 * \date   2022-12-06
 */

/*
 * Copyright (C) 2022 Genode Labs GmbH
 *
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _VIRTIO_INPUT_H_
#define _VIRTIO_INPUT_H_

#include <input/event.h>
#include <input_session/client.h>
#include <gui_session/gui_session.h>
#include <timer_session/connection.h>
#include <virtio_device.h>

namespace Vmm {
	class Virtio_input_device;
	using namespace Genode;
}


namespace Linux_evdev
{
	enum Type {
		EV_SYNC = 0x0,
		EV_KEY  = 0x1,
		EV_REL  = 0x2,
		EV_ABS  = 0x3,
		EV_REP  = 0x14
	};

	enum Relative {
		REL_WHEEL       = 8,
		EV_REL_FEATURES = 1U << REL_WHEEL
	};

	enum Absolute {
		ABS_X              = 0,
		ABS_Y              = 1,
		ABS_MT_SLOT        = 0x2f,
		ABS_MT_POSITION_X  = 0x35,
		ABS_MT_POSITION_Y  = 0x36,
		ABS_MT_TRACKING_ID = 0x39,
		EV_ABS_FEATURES    = (1U << ABS_X) | (1U << ABS_Y)
	};

	enum Property { INPUT_PROP_DIRECT = 1 };

	enum Key { BTN_TOUCH = 0x14a };
};


class Vmm::Virtio_input_device : public Virtio_device<Virtio_split_queue, 2>
{
	private:

		Env                       &_env;
		Heap                      &_heap;
		Input::Session_client     &_input;
		Attached_dataspace         _input_ds { _env.rm(), _input.dataspace() };
		Input::Event const * const _events   {
			_input_ds.local_addr<Input::Event>() };

		unsigned _num_events { 0U    };
		unsigned _idx_events { 0U    };

		/* evdev events of one Genode event, until the guest took them */
		struct Evdev_event { uint16_t type, code; int32_t value; };

		enum { MAX_PENDING = 16 };

		Evdev_event _pending[MAX_PENDING] { };
		unsigned    _pending_head  { 0 };
		unsigned    _pending_count { 0 };

		void _queue_event(uint16_t type, uint16_t code, int32_t value)
		{
			if (_pending_count == MAX_PENDING)
				return;
			_pending[(_pending_head + _pending_count++) % MAX_PENDING] =
				{ type, code, value };
		}

		/*
		 * With 'touch', the device is a multi-touch screen (evdev protocol
		 * B, INPUT_PROP_DIRECT) of the GUI's touch points; else a tablet
		 * whose pointer a touch moves.
		 */
		bool const _touch;
		bool const _focus_sleep;   /* KEY_SLEEP/KEY_WAKEUP on focus changes */

		/*
		 * The sleep key waits: a touch of another window, as the shell's
		 * volume control, takes the focus for a moment only
		 */
		enum { SLEEP_DELAY_US = 1000*1000 };

		Timer::Connection _sleep_timer { _env };

		bool _sleep_pending { false };
		bool _asleep        { false };

		enum { SLOTS = 10 };

		bool     _contact[SLOTS] { };
		unsigned _contacts       { 0 };
		int      _tracking_id    { 0 };

		/*
		 * Range of the absolute axes: the configured size, or a fixed one
		 * that the positions in the GUI window are scaled to, because the
		 * window's size is known and may change after the guest read the
		 * range
		 */
		enum { ABS_RANGE = 32768 };

		Gui::Connection &_gui;
		Gui::Area const  _configured;
		Gui::Area const  _area { _configured.valid() ? _configured
		                                             : Gui::Area(ABS_RANGE, ABS_RANGE) };
		Gui::Area        _window { _area };

		void _update_window()
		{
			if (_configured.valid())
				return;

			_gui.window().with_result(
				[&] (Gui::Rect rect) { if (rect.valid()) _window = rect.area; },
				[&] (Gui::Undefined) { });
		}

		int _scaled(int v, unsigned window, unsigned range) const
		{
			if (window == range)
				return v;

			long const scaled = (long)v * range / window;
			return (int)Genode::max(0L, Genode::min(scaled, (long)range - 1));
		}

		Cpu::Signal_handler<Virtio_input_device> _handler;
		Cpu::Signal_handler<Virtio_input_device> _sleep_handler;

		struct Virtio_input_event : Mmio<8>
		{
			struct Type  : Register<0, 16> {};
			struct Code  : Register<2, 16> {};
			struct Value : Register<4, 32> {};

			using Mmio::Mmio;
		};

		struct Configuration_area : Mmio_register
		{
			Virtio_input_device &dev;

			struct Abs_info
			{
				enum { SIZE = 20 };

				uint32_t min;
				uint32_t max;
				uint32_t fuzz;
				uint32_t flat;
			};

			enum Offsets
			{
				SELECT      = 0,
				SUB_SELECT  = 1,
				SIZE        = 2,
				DATA        = 8,
				DATA_MAX    = DATA + 128,
			};

			enum Select {
				UNSET      = 0x00,
				ID_NAME    = 0x01,
				ID_SERIAL  = 0x02,
				ID_DEVIDS  = 0x03,
				PROP_BITS  = 0x10,
				EV_BITS    = 0x11,
				ABS_INFO   = 0x12,
			};

			uint8_t _select     { 0 };
			uint8_t _sub_select { 0 };

			String<16> _name   { "vinput0" };
			String<16> _serial { "serial0" };
			String<16> _dev_id { "0"       };

			uint8_t _size()
			{
				using namespace Linux_evdev;

				switch (_select) {
				case ID_NAME:    return (uint8_t)(_name.length()   - 1);
				case ID_SERIAL:  return (uint8_t)(_serial.length() - 1);
				case ID_DEVIDS:  return (uint8_t)(_dev_id.length() - 1);
				case PROP_BITS:  return dev._touch ? 1 : 0;
				case EV_BITS:
					switch (_sub_select) {
					case EV_KEY: return dev._touch ? 42 : 36;
					case EV_REL: return dev._touch ? 0 : 2;
					case EV_ABS: return dev._touch ? 8 : 1;
					case EV_REP: return 1;
					default:     return 0; /* Unsupported */
					};
				case ABS_INFO:   return 20;
				default:         break;
				};

				error("Unknown size for ", _select, " ", _sub_select);
				return 0;
			}

			Register _data(Register off)
			{
				using namespace Linux_evdev;

				switch (_select) {
				case ID_NAME:
					return (off < (_name.length()-1)) ? _name.string()[off] : 0;
				case ID_SERIAL:
					return (off < (_serial.length()-1)) ? _serial.string()[off]
					                                    : 0;
				case ID_DEVIDS:
					return (off < (_dev_id.length()-1)) ? _dev_id.string()[off]
					                                    : 0;
				case PROP_BITS:
					return (off == 0) ? 1u << INPUT_PROP_DIRECT : 0;
				case EV_BITS:
					if (!dev._touch)
						switch (_sub_select) {
						case EV_ABS: return EV_ABS_FEATURES;
						case EV_REL: return EV_REL_FEATURES;
						case EV_KEY: return 0xffffffff;
						default: return 0;
						};

					/*
					 * A touchscreen with the keys of a keyboard: no
					 * buttons of a mouse or pen, which would make it a
					 * pointer or tablet for the guest
					 */
					switch (_sub_select) {
					case EV_ABS:
						{
							uint64_t const bits = (1ULL << ABS_X)
							                    | (1ULL << ABS_Y)
							                    | (1ULL << ABS_MT_SLOT)
							                    | (1ULL << ABS_MT_POSITION_X)
							                    | (1ULL << ABS_MT_POSITION_Y)
							                    | (1ULL << ABS_MT_TRACKING_ID);
							return (off < 8) ? (bits >> (off*8)) & 0xff : 0;
						}
					case EV_KEY:
						if (off < 32) return 0xff;
						return (off == BTN_TOUCH / 8) ? 1u << (BTN_TOUCH % 8) : 0;
					default: return 0;
					};
				case ABS_INFO:
					if (off != 4) return 0;
					switch (_sub_select) {
					case ABS_X:              return dev._area.w - 1;
					case ABS_Y:              return dev._area.h - 1;
					case ABS_MT_POSITION_X:  return dev._area.w - 1;
					case ABS_MT_POSITION_Y:  return dev._area.h - 1;
					case ABS_MT_SLOT:        return SLOTS - 1;
					case ABS_MT_TRACKING_ID: return 0xffff;
					default:                 return 0;
					};
				default: break;
				};

				error("Invalid data offset for selectors ",
				      _select, " ", _sub_select);
				return 0;
			}

			Register read(Address_range &range, Cpu &) override
			{
				if (range.start() == SIZE)
					return _size();

				if (range.start() >= DATA && range.start() < DATA_MAX)
					return _data(range.start()-DATA);

				error("Reading from virtio input config space ",
				      "at offset ", range.start(), " is not allowed");
				return 0;
			}

			void write(Address_range &range, Cpu &, Register v) override
			{
				switch (range.start()) {
				case SELECT:     _select     = (uint8_t)v; return;
				case SUB_SELECT: _sub_select = (uint8_t)v; return;
				default:
					error("Writing to virtio input config space ",
					      "at offset ", range.start(), " is not allowed");
				}
			}

			Configuration_area(Virtio_input_device &device)
			:
				Mmio_register("Input config area", Mmio_register::RO,
				              0x100, 0xa4, device.registers()),
				dev(device) { }
		} _config_area{ *this };

		/* a key pressed and released */
		void _queue_press(Input::Keycode key)
		{
			using namespace Linux_evdev;

			for (int press = 1; press >= 0; press--) {
				_queue_event(EV_KEY, (uint16_t)key, press);
				_queue_event(EV_SYNC, 0, 0);
			}
		}

		/* the evdev events of a Genode event, to '_pending' */
		void _translate(Input::Event const &event)
		{
			using namespace Linux_evdev;

			auto sync = [&] { _queue_event(EV_SYNC, 0, 0); };

			auto key = [&] (Input::Keycode key, bool press) {

				/* the touchscreen reports contacts by itself */
				if (_touch && key == Input::BTN_TOUCH)
					return;

				if (!_touch && key == Input::BTN_TOUCH)
					key = Input::BTN_LEFT;

				_queue_event(EV_KEY, (uint16_t)key, press);
				sync();
			};

			/*
			 * Without the keyboard focus (another app in front, the
			 * screen locked or off) for a while, the guest goes to sleep as
			 * at its power key, and wakes up with the focus
			 */
			if (_focus_sleep && event.focus_leave() && !_asleep) {
				_sleep_pending = true;
				_sleep_timer.trigger_once(SLEEP_DELAY_US);
			}
			if (_focus_sleep && event.focus_enter()) {
				if (!_sleep_pending)
					_queue_press(Input::KEY_WAKEUP);
				_sleep_pending = false;
				_asleep        = false;
			}

			event.handle_press([&] (Input::Keycode k, Genode::Codepoint) {
				key(k, true); });
			event.handle_release([&] (Input::Keycode k) {
				key(k, false); });

			auto position = [&] (uint16_t code_x, uint16_t code_y, int x, int y) {
				_queue_event(EV_ABS, code_x, _scaled(x, _window.w, _area.w));
				_queue_event(EV_ABS, code_y, _scaled(y, _window.h, _area.h));
			};

			if (!_touch) {
				event.handle_absolute_motion([&] (int x, int y) {
					position(ABS_X, ABS_Y, x, y); sync(); });
				event.handle_touch([&] (Input::Touch_id, float x, float y) {
					position(ABS_X, ABS_Y, int(x), int(y)); sync(); });
				return;
			}

			event.handle_touch([&] (Input::Touch_id id, float x, float y) {

				unsigned const slot = id.value % SLOTS;
				bool const begin = !_contact[slot];

				_queue_event(EV_ABS, ABS_MT_SLOT, (int32_t)slot);
				if (begin) {
					_contact[slot] = true;
					_contacts++;
					_queue_event(EV_ABS, ABS_MT_TRACKING_ID, _tracking_id);
					_tracking_id = (_tracking_id + 1) & 0xffff;
				}
				position(ABS_MT_POSITION_X, ABS_MT_POSITION_Y, int(x), int(y));
				if (begin && _contacts == 1)
					_queue_event(EV_KEY, BTN_TOUCH, 1);
				position(ABS_X, ABS_Y, int(x), int(y));
				sync();
			});

			event.handle_touch_release([&] (Input::Touch_id id) {

				unsigned const slot = id.value % SLOTS;
				if (!_contact[slot])
					return;

				_contact[slot] = false;
				_contacts--;
				_queue_event(EV_ABS, ABS_MT_SLOT, (int32_t)slot);
				_queue_event(EV_ABS, ABS_MT_TRACKING_ID, -1);
				if (_contacts == 0)
					_queue_event(EV_KEY, BTN_TOUCH, 0);
				sync();
			});
		}

		void _handle_input()
		{
			if (!_queue[0].constructed())
				return;

			bool irq = _queue[0]->notify([&] (Byte_range_ptr const &data) {
				if (data.num_bytes < Virtio_input_event::SIZE) {
					warning("wrong virtioqueue packet size for input ", data.num_bytes);
					return 0UL;
				}

				/* translate Genode events until one gave evdev events */
				while (!_pending_count) {

					if (_num_events == _idx_events) {
						_num_events = _input.flush();
						_idx_events = 0;
					}

					if (_num_events == _idx_events)
						return 0UL;

					Input::Event const event = _events[_idx_events++];
					if (event.valid())
						_translate(event);
				}

				Evdev_event const e = _pending[_pending_head];
				_pending_head = (_pending_head + 1) % MAX_PENDING;
				_pending_count--;

				Virtio_input_event vie(data);
				vie.write<Virtio_input_event::Type>(e.type);
				vie.write<Virtio_input_event::Code>(e.code);
				vie.write<Virtio_input_event::Value>((uint32_t)e.value);
				return data.num_bytes;
			});

			if (irq) _buffer_notification();
		}

		/* entrypoint context, the only one that talks to the GUI server */
		void _handle_input_signal()
		{
			Genode::Mutex::Guard guard(_mutex);

			_update_window();
			_handle_input();
		}

		/* the focus did not come back in time */
		void _handle_sleep_timer()
		{
			Genode::Mutex::Guard guard(_mutex);

			if (!_sleep_pending)
				return;

			_sleep_pending = false;
			_asleep        = true;
			_queue_press(Input::KEY_SLEEP);
			_handle_input();
		}

		void _notify(unsigned idx) override
		{
			if (idx) {
				error("VirtIO input queue for status event not implemented");
				return;
			}
			_handle_input();
		}

		enum Device_id { INPUT = 18 };

		/*
		 * Noncopyable
		 */
		Virtio_input_device(Virtio_input_device const &);
		Virtio_input_device &operator = (Virtio_input_device const &);

	public:

		Virtio_input_device(const char * const     name,
		                    const uint64_t         addr,
		                    const uint64_t         size,
		                    unsigned               irq,
		                    Cpu                   &cpu,
		                    Mmio_bus              &bus,
		                    Ram                   &ram,
		                    Virtio_device_list    &list,
		                    Env                   &env,
		                    Heap                  &heap,
		                    Gui::Connection       &gui,
		                    Gui::Area              area,
		                    bool                   touch,
		                    bool                   focus_sleep)
		:
			Virtio_device<Virtio_split_queue, 2>(name, addr, size, irq,
			                                     cpu, bus, ram, list, INPUT),
			_env(env), _heap(heap), _input(gui.input), _touch(touch),
			_focus_sleep(focus_sleep),
			_gui(gui), _configured(area),
			_handler(cpu, env.ep(), *this, &Virtio_input_device::_handle_input_signal),
			_sleep_handler(cpu, env.ep(), *this, &Virtio_input_device::_handle_sleep_timer)
		{
			_input.sigh(_handler);
			_sleep_timer.sigh(_sleep_handler);
		}
};

#endif /* _VIRTIO_INPUT_H_ */
