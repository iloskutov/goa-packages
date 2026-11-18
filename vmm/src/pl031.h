/*
 * \brief  PL031 real-time clock of the VMM
 * \author Ivan Loskutov
 * \date   2026-11-18
 *
 * At the address of the clock of Qemu's virt machine. RTCDR counts the
 * seconds since 1970: from the Rtc session at the start of the VM if the
 * config has 'rtc: yes' (else from 0), plus the time elapsed since then. A
 * write of RTCLR sets it. No alarm interrupt.
 */

/*
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _SRC__SERVER__VMM__PL031_H_
#define _SRC__SERVER__VMM__PL031_H_

#include <rtc_session/connection.h>
#include <timer_session/connection.h>

#include <mmio.h>

namespace Vmm { class Pl031; }


class Vmm::Pl031 : public Vmm::Mmio_device
{
	private:

		Timer::Connection _timer;

		uint64_t _base_s   { 0 };   /* seconds since 1970 at '_start_us' */
		uint64_t _start_us { 0 };

		uint64_t _us() { return _timer.curr_time().trunc_to_plain_us().value; }

		uint64_t _now() { return _base_s + (_us() - _start_us) / 1000000; }

		void _load(uint64_t s) { _base_s = s; _start_us = _us(); }

		/* days since 1970-01-01 of a date of the Gregorian calendar */
		static int64_t _days(int64_t y, unsigned m, unsigned d)
		{
			y -= m <= 2;
			int64_t  const era = (y >= 0 ? y : y - 399) / 400;
			unsigned const yoe = (unsigned)(y - era * 400);
			unsigned const doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
			unsigned const doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
			return era * 146097 + (int64_t)doe - 719468;
		}

		struct Rtcdr : Mmio_register
		{
			Pl031 &rtc;

			Register read(Address_range &, Cpu &) override { return (uint32_t)rtc._now(); }

			Rtcdr(Space &device, Pl031 &rtc)
			: Mmio_register("RTCDR", Mmio_register::RO, 0x0, 4, device), rtc(rtc) { }
		} _rtcdr { registers(), *this };

		struct Rtclr : Mmio_register
		{
			Pl031 &rtc;

			void write(Address_range &access, Cpu &cpu, Register v) override
			{
				Mmio_register::write(access, cpu, v);
				rtc._load((uint32_t)v);
			}

			Rtclr(Space &device, Pl031 &rtc)
			: Mmio_register("RTCLR", Mmio_register::RW, 0x8, 4, device), rtc(rtc) { }
		} _rtclr { registers(), *this };

		struct Dummy {
			Mmio_register regs[14];
		} _reg_container { .regs = {
			{ "RTCMR",        Mmio_register::RW, 0x04,  4, registers(), 0    },
			{ "RTCCR",        Mmio_register::RW, 0x0c,  4, registers(), 1    },
			{ "RTCIMSC",      Mmio_register::RW, 0x10,  4, registers(), 0    },
			{ "RTCRIS",       Mmio_register::RO, 0x14,  4, registers(), 0    },
			{ "RTCMIS",       Mmio_register::RO, 0x18,  4, registers(), 0    },
			{ "RTCICR",       Mmio_register::WO, 0x1c,  4, registers(), 0    },
			{ "RTCPERIPHID0", Mmio_register::RO, 0xfe0, 4, registers(), 0x31 },
			{ "RTCPERIPHID1", Mmio_register::RO, 0xfe4, 4, registers(), 0x10 },
			{ "RTCPERIPHID2", Mmio_register::RO, 0xfe8, 4, registers(), 0x14 },
			{ "RTCPERIPHID3", Mmio_register::RO, 0xfec, 4, registers(), 0x00 },
			{ "RTCPCELLID0",  Mmio_register::RO, 0xff0, 4, registers(), 0x0d },
			{ "RTCPCELLID1",  Mmio_register::RO, 0xff4, 4, registers(), 0xf0 },
			{ "RTCPCELLID2",  Mmio_register::RO, 0xff8, 4, registers(), 0x05 },
			{ "RTCPCELLID3",  Mmio_register::RO, 0xffc, 4, registers(), 0xb1 },
		}};

	public:

		Pl031(const char * const name,
		      uint64_t     const addr,
		      uint64_t     const size,
		      Space             &bus,
		      Genode::Env       &env,
		      bool         const rtc)
		:
			Mmio_device(name, addr, size, bus), _timer(env)
		{
			uint64_t s = 0;
			if (rtc) {
				Rtc::Timestamp const t = Rtc::Connection(env).current_time();
				s = (uint64_t)(_days(t.year, t.month, t.day) * 86400
				               + t.hour * 3600 + t.minute * 60 + t.second);
				Genode::log("PL031 starts at ", t);
			}
			_load(s);
		}
};

#endif /* _SRC__SERVER__VMM__PL031_H_ */
