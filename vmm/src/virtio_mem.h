/*
 * \brief  Virtio memory device: the guest gives RAM back and takes it again
 * \author Ivan Loskutov
 * \date   2027-01-02
 *
 * The device asks the guest for a size ('requested_size'), the guest plugs
 * and unplugs blocks until it has it. Unlike with a balloon, whole blocks
 * are freed, and the guest does not touch a block without asking first.
 *
 * The size follows the VMM's RAM quota:
 *
 * - The parent wants RAM back (yield request): the size is lowered in
 *   steps, as Android kills its apps if much RAM is gone at once. Each step
 *   the guest took is given to the parent.
 * - There is free quota besides what the rest of the VMM may need: the
 *   size is raised. This is looked up once per second while the guest
 *   has less than the maximum. There is no signal for it: with a handler
 *   for it, allocations would no longer wait for the parent.
 */

/*
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _VIRTIO_MEM_H_
#define _VIRTIO_MEM_H_

#include <timer_session/connection.h>
#include <util/arg_string.h>

#include <extra_ram.h>
#include <virtio_chain_queue.h>

namespace Vmm { class Virtio_mem; }


class Vmm::Virtio_mem : public Virtio_device<Virtio_chain_queue, 1>
{
	private:

		enum { DEVICE_ID = 24, FEATURE_UNPLUGGED_INACCESSIBLE = 1 << 1 };

		enum : unsigned { MB = 1 << 20 };

		enum : size_t {
			/* free quota left alone: Mesa and the GPU buffers need RAM too */
			RESERVE = 96ul*MB,
			/* given back in addition, or the next allocation asks for more at once */
			SLACK   = 32ul*MB,
			/* the parent first takes all that is free: for allocations until the
			   guest gave something back, as it cannot while the VMM waits for RAM */
			YIELD_RAM = 16ul*MB };

		enum : unsigned {
			STEP         = (64ul*MB)/Extra_ram::BLOCK_SIZE,
			/* never asked for: Linux needs seconds to clear the last blocks,
			   Android stalls meanwhile and kills the app in front */
			KEEP         = (64ul*MB)/Extra_ram::BLOCK_SIZE,
			STEP_US      = 200*1000,
			IDLE_US      = 1000*1000,
			GIVE_UP_TICKS = 20 };   /* steps without progress of the guest */

		enum Request_type : uint16_t { PLUG = 0, UNPLUG = 1, UNPLUG_ALL = 2, STATE = 3 };

		struct Request
		{
			uint16_t type, _pad[3];
			uint64_t addr;
			uint16_t num_blocks, _pad2[3];
		} __attribute__((packed));

		enum Response_type : uint16_t { ACK = 0, NACK = 1, BUSY = 2, ERROR = 3 };

		struct Response { uint16_t type, _pad[3], state; } __attribute__((packed));

		Env               &_env;
		Extra_ram         &_extra;
		Timer::Connection  _timer { _env };

		/* in blocks: what the guest shall have, and is asked for now */
		unsigned _goal      = 0;
		unsigned _requested = 0;

		Constructible<Attached_ram_dataspace> _yield_ram { };

		void _hold_yield_ram()
		{
			if (!_yield_ram.constructed() && _avail() >= 2*YIELD_RAM)
				_yield_ram.construct(_env.ram(), _env.rm(), YIELD_RAM);
		}

		bool     _yielding = false;
		unsigned _last     = 0;    /* plugged at the last step */
		unsigned _stuck    = 0;

		Cpu::Signal_handler<Virtio_mem> _yield_handler;
		Cpu::Signal_handler<Virtio_mem> _timer_handler;

		Mem_blocks const &_blocks() const { return _extra.blocks(); }

		size_t _avail() { return _env.pd().stats().ram.avail().value; }

		struct Configuration_area : Mmio_register
		{
			Virtio_mem &_dev;

			Register read(Address_range &range, Cpu &) override
			{
				Mem_blocks const &blocks = _dev._blocks();

				/* struct virtio_mem_config, 64-bit values but the 2nd */
				uint64_t const values[] {
					blocks.block_size,
					0,                                      /* node_id */
					blocks.base,
					blocks.size(),                          /* region_size */
					blocks.size(),                          /* usable_region_size */
					blocks.plugged()*blocks.block_size,
					_dev._requested *blocks.block_size };

				uint64_t const start = range.start(), i = start/8, shift = (start % 8)*8;
				if (i >= sizeof(values)/sizeof(values[0]))
					return 0;
				uint64_t const value = values[i] >> shift;
				return range.size() >= 8 ? value : value & ((1ull << range.size()*8) - 1);
			}

			Configuration_area(Virtio_mem &device)
			:
				Mmio_register("Configuration_area", Mmio_register::RO,
				              0x100, 56, device.registers()),
				_dev(device) { }
		} _config_area { *this };

		Response _handle(Request const &r)
		{
			Response response { ERROR, { }, 0 };

			if (r.type == UNPLUG_ALL) {
				_extra.unplug({ 0, _blocks().count });
				response.type = ACK;
				return response;
			}

			_blocks().with_range(r.addr, r.num_blocks, [&] (Mem_blocks::Range const range) {
				Mem_blocks::State const state = _blocks().state(range);

				switch (r.type) {
				case PLUG:
					if (state != Mem_blocks::State::UNPLUGGED)
						return;
					if (_blocks().plugged() + range.count > _requested)
						response.type = NACK;
					else if (_avail() < range.count*_blocks().block_size + SLACK)
						response.type = BUSY;
					else
						response.type = _extra.plug(range) ? ACK : BUSY;
					return;
				case UNPLUG:
					if (state != Mem_blocks::State::PLUGGED)
						return;
					_extra.unplug(range);
					response.type = ACK;
					return;
				case STATE:
					response.type  = ACK;
					response.state = uint16_t(state);
					return;
				} });
			return response;
		}

		void _notify(unsigned) override
		{
			bool done = false;
			_queue[0]->for_each_new([&] (Virtio_chain_queue::Index head) {

				Request request  { };
				size_t  received = 0, written = 0;
				bool    answered = false;

				_queue[0]->for_each_buffer(head, [&] (Byte_range_ptr const &data, bool writeable) {
					if (!writeable) {
						size_t const n = min(sizeof(request) - received, data.num_bytes);
						memcpy((char *)&request + received, data.start, n);
						received += n;
						return;
					}
					if (answered || data.num_bytes < sizeof(Response))
						return;
					Response const response = received == sizeof(request)
					                        ? _handle(request) : Response { ERROR, { }, 0 };
					memcpy(data.start, &response, sizeof(response));
					written  = sizeof(response);
					answered = true;
				});
				_queue[0]->complete(head, written);
				done = true;
			});
			if (done && _queue[0]->inject_irq())
				_buffer_notification();
		}

		void _request(unsigned blocks)
		{
			if (blocks == _requested)
				return;
			_requested = blocks;
			_config_notification();
		}

		/* what fits into the free quota besides the reserve */
		unsigned _affordable()
		{
			size_t const avail = _avail();
			uint64_t const more = avail > RESERVE ? (avail - RESERVE)/Extra_ram::BLOCK_SIZE : 0;
			return unsigned(min(uint64_t(_blocks().count), _blocks().plugged() + more));
		}

		void _handle_yield()
		{
			Genode::Mutex::Guard guard(_mutex);

			_yield_ram.destruct();

			size_t const wanted =
				Arg_string::find_arg(_env.parent().yield_request().string(), "ram_quota").ulong_value(0);
			if (!wanted)
				return;

			size_t   const avail   = _avail(), needed = wanted + SLACK;
			unsigned const missing = needed > avail
			                       ? unsigned((needed - avail + Extra_ram::BLOCK_SIZE - 1)/Extra_ram::BLOCK_SIZE) : 0;

			unsigned const plugged = _blocks().plugged();

			_goal = max(min(plugged, unsigned(KEEP)), plugged - min(plugged, missing));

			/* enough is free already */
			if (!missing) {
				_request(min(_requested, plugged));
				_env.parent().yield_response();
				if (!_yielding)
					_timer.trigger_once(IDLE_US);
				return;
			}
			if (_yielding)
				return;   /* more of it, in the steps of the timer */

			_yielding  = true;
			_stuck     = 0;
			_last      = plugged;
			_request(min(_requested, _last));
			_timer.trigger_once(1000);
		}

		void _handle_timer()
		{
			Genode::Mutex::Guard guard(_mutex);

			unsigned const plugged = _blocks().plugged();

			if (_yielding) {
				_stuck = (plugged == _last) ? _stuck + 1 : 0;

				if (plugged <= _goal || _stuck == GIVE_UP_TICKS) {
					if (plugged > _goal)
						warning("extra RAM: the guest keeps ", plugged, " blocks, not ", _goal);
					_yielding = false;
					_request(plugged);
				}
				/* the next step once the guest did the last one */
				else if (plugged <= _requested)
					_request(max(_goal, _requested - min(_requested, unsigned(STEP))));

				/*
				 * The parent takes what is free, and asks again if it wants
				 * more. Without anything free, it would do so at once. What
				 * is free if the guest gave nothing is the reserve: kept.
				 */
				if (plugged < _last || !_yielding)
					_hold_yield_ram();
				if (plugged < _last && _avail() >= MB)
					_env.parent().yield_response();
				_last = plugged;

				_timer.trigger_once(_yielding ? STEP_US : IDLE_US);
				return;
			}

			_hold_yield_ram();

			unsigned const affordable = _affordable();
			if (affordable > _requested && plugged >= _requested)
				_request(affordable);

			if (_requested < _blocks().count)
				_timer.trigger_once(IDLE_US);
		}

	public:

		Virtio_mem(const char * const  name,
		           const uint64_t      addr,
		           const uint64_t      size,
		           unsigned            irq,
		           Cpu                &cpu,
		           Mmio_bus           &bus,
		           Ram                &ram,
		           Virtio_device_list &list,
		           Env                &env,
		           Extra_ram          &extra)
		:
			Virtio_device<Virtio_chain_queue, 1>(name, addr, size, irq, cpu, bus, ram,
			                                     list, DEVICE_ID),
			_env(env), _extra(extra),
			_yield_handler(cpu, env.ep(), *this, &Virtio_mem::_handle_yield),
			_timer_handler(cpu, env.ep(), *this, &Virtio_mem::_handle_timer)
		{
			_dev_feature.set(FEATURE_UNPLUGGED_INACCESSIBLE);

			_hold_yield_ram();
			_requested = _affordable();
			_timer.sigh(_timer_handler);
			_timer.trigger_once(IDLE_US);
			_env.parent().yield_sigh(_yield_handler);
		}
};

#endif /* _VIRTIO_MEM_H_ */
