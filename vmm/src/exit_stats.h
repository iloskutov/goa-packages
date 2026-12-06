/*
 * \brief  Exits of a vCPU by reason, logged periodically
 * \author Ivan Loskutov
 * \date   2026-12-06
 *
 * With the config attribute 'exit_stats_s', each vCPU logs every that
 * many seconds how often its entrypoint handled it, and why: the interrupt
 * the kernel injected (the virtual timer, the maintenance interrupt of an
 * EOI), a recall without exit (a device's interrupt, a timeout), an
 * interrupt exit, or the trap of the guest (HVC, SGI1R, another system
 * register, MMIO, WFI). One handling may count twice, e.g. an EOI that
 * came with a trap. The MMIO accesses are also counted per guest page,
 * the most frequent pages are logged (GIC or virtio device), the other
 * system registers by their encoding (op0, op1, CRn, CRm, op2).
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _SRC__SERVER__VMM__EXIT_STATS_H_
#define _SRC__SERVER__VMM__EXIT_STATS_H_

#include <base/log.h>

namespace Vmm { struct Exit_stats; }


struct Vmm::Exit_stats
{
	enum Reason { VTIMER, EOI, RECALL, IRQ, HVC, SGI, SYSREG, MMIO, WFI, OTHER, COUNT };

	static char const *name(unsigned r)
	{
		static char const *names[COUNT] = {
			"vtimer", "eoi", "recall", "irq", "hvc", "sgi", "sysreg", "mmio", "wfi", "other" };
		return r < COUNT ? names[r] : "?";
	}

	enum { SLOTS = 16, LOGGED = 4 };

	/*
	 * The most frequent keys: a new key replaces the least frequent one,
	 * which loses its count
	 */
	struct Top
	{
		struct Slot { Genode::uint64_t key, n; };

		Slot slots[SLOTS] { };

		void count(Genode::uint64_t key)
		{
			Slot *least = &slots[0];
			for (Slot &s : slots) {
				if (s.n && s.key == key) { s.n++; return; }
				if (s.n < least->n) least = &s;
			}
			*least = { key, 1 };
		}

		void most(Slot (&out)[LOGGED]) const
		{
			for (Slot &o : out) o = { };
			for (Slot const &s : slots)
				for (unsigned i = 0; i < LOGGED; i++)
					if (s.n > out[i].n) {
						for (unsigned j = LOGGED - 1; j > i; j--)
							out[j] = out[j - 1];
						out[i] = s;
						break;
					}
		}

		void reset() { for (Slot &s : slots) s = { }; }
	};

	unsigned const   _period_s;
	Genode::uint64_t _signals       { 0 };
	Genode::uint64_t _count[COUNT]  { };
	Top              _pages         { };
	Top              _sysregs       { };
	Genode::uint64_t _last          { 0 };

	static Genode::uint64_t _ticks()
	{
		Genode::uint64_t v;
		asm volatile ("isb; mrs %0, cntpct_el0" : "=r" (v));
		return v;
	}

	static Genode::uint64_t _freq()
	{
		Genode::uint64_t v;
		asm volatile ("mrs %0, cntfrq_el0" : "=r" (v));
		return v;
	}

	Exit_stats(unsigned period_s) : _period_s(period_s) { }

	bool enabled() const { return _period_s; }

	void count(Reason r) { _count[r]++; }

	void mmio(Genode::uint64_t ipa)
	{
		_count[MMIO]++;
		_pages.count(ipa & ~0xfffULL);
	}

	/**
	 * \param encoding  op0, op1, CRn, CRm, op2 as hex digits 0xABCDE
	 */
	void sysreg(Genode::uint64_t encoding)
	{
		_count[SYSREG]++;
		_sysregs.count(encoding);
	}

	/**
	 * Count one handling, log once the period passed
	 */
	void signal(unsigned vcpu)
	{
		_signals++;
		Genode::uint64_t const now = _ticks();
		if (!_last) { _last = now; return; }
		if (now - _last < _period_s*_freq())
			return;

		using namespace Genode;

		Top::Slot pages[LOGGED], regs[LOGGED];
		_pages.most(pages);
		_sysregs.most(regs);

		log("vcpu ", vcpu, " exits in ", (now - _last)/(_freq()/1000), " ms: ",
		    _signals, " handled,",
		    " ", name(VTIMER), " ", _count[VTIMER], " ", name(EOI), " ", _count[EOI],
		    " ", name(RECALL), " ", _count[RECALL], " ", name(IRQ), " ", _count[IRQ],
		    " ", name(HVC), " ", _count[HVC], " ", name(SGI), " ", _count[SGI],
		    " ", name(SYSREG), " ", _count[SYSREG], " ", name(MMIO), " ", _count[MMIO],
		    " ", name(WFI), " ", _count[WFI], " ", name(OTHER), " ", _count[OTHER],
		    "; mmio pages",
		    " ", Hex(pages[0].key), " ", pages[0].n, " ", Hex(pages[1].key), " ", pages[1].n,
		    " ", Hex(pages[2].key), " ", pages[2].n, " ", Hex(pages[3].key), " ", pages[3].n,
		    "; sysregs",
		    " ", Hex(regs[0].key), " ", regs[0].n, " ", Hex(regs[1].key), " ", regs[1].n,
		    " ", Hex(regs[2].key), " ", regs[2].n, " ", Hex(regs[3].key), " ", regs[3].n);

		_signals = 0;
		for (Genode::uint64_t &c : _count) c = 0;
		_pages.reset();
		_sysregs.reset();
		_last = now;
	}
};

#endif /* _SRC__SERVER__VMM__EXIT_STATS_H_ */
