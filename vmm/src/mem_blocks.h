/*
 * \brief  Which blocks of the guest's extra RAM are plugged
 * \author Ivan Loskutov
 * \date   2027-01-02
 *
 * The state of the virtio-mem device and its answers to the guest's
 * requests. Address and number of blocks come from the guest and may be
 * anything. No Genode dependencies, host test: test/test_mem_blocks.cc.
 */

/*
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _MEM_BLOCKS_H_
#define _MEM_BLOCKS_H_

#include <stdint.h>

namespace Vmm { class Mem_blocks; }


class Vmm::Mem_blocks
{
	public:

		static constexpr unsigned MAX = 4096;

		enum class State : uint16_t { PLUGGED = 0, UNPLUGGED = 1, MIXED = 2 };

		struct Range { unsigned first, count; };

		uint64_t const base;
		uint64_t const block_size;
		unsigned const count;

	private:

		bool     _plugged[MAX] { };
		unsigned _num_plugged = 0;

	public:

		Mem_blocks(uint64_t base, uint64_t size, uint64_t block_size)
		:
			base(base), block_size(block_size),
			count(size/block_size < MAX ? unsigned(size/block_size) : MAX)
		{ }

		unsigned plugged() const { return _num_plugged; }

		bool plugged(unsigned i) const { return i < count && _plugged[i]; }

		uint64_t size() const { return count*block_size; }

		/**
		 * Call 'fn' with the blocks of a request, false if it is invalid
		 */
		bool with_range(uint64_t addr, uint64_t num, auto const &fn) const
		{
			if (addr < base || (addr - base) % block_size || !num)
				return false;

			uint64_t const first = (addr - base)/block_size;
			if (first >= count || num > count - first)
				return false;

			fn(Range { unsigned(first), unsigned(num) });
			return true;
		}

		State state(Range r) const
		{
			unsigned n = 0;
			for (unsigned i = 0; i < r.count; i++)
				if (_plugged[r.first + i]) n++;
			return n == r.count ? State::PLUGGED
			     : n            ? State::MIXED : State::UNPLUGGED;
		}

		void set(unsigned i, bool plugged)
		{
			if (i >= count || _plugged[i] == plugged)
				return;
			_plugged[i] = plugged;
			if (plugged) _num_plugged++; else _num_plugged--;
		}

		/**
		 * Whether the bytes at 'offset' from 'base' are all plugged
		 */
		bool accessible(uint64_t offset, uint64_t num_bytes) const
		{
			if (!num_bytes || offset >= size() || num_bytes > size() - offset)
				return false;

			for (uint64_t i = offset/block_size; i <= (offset + num_bytes - 1)/block_size; i++)
				if (!_plugged[i]) return false;
			return true;
		}
};

#endif /* _MEM_BLOCKS_H_ */
