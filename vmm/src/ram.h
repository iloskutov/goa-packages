/*
 * \brief  VMM ram object
 * \author Stefan Kalkowski
 * \date   2019-07-18
 */

/*
 * Copyright (C) 2019 Genode Labs GmbH
 *
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _SRC__SERVER__VMM__RAM_H_
#define _SRC__SERVER__VMM__RAM_H_

#include <base/stdint.h>
#include <exception.h>

#include <extra_ram.h>

namespace Vmm { class Ram; }


class Vmm::Ram {

	private:

		using Byte_range_ptr = Genode::Byte_range_ptr;
		using addr_t = Genode::addr_t;
		using size_t = Genode::size_t;

		addr_t const _guest_base;
		Byte_range_ptr const _local_range;
		Extra_ram     *const _extra;   /* follows the fixed RAM, if any */

		bool _accessible(addr_t offset, size_t num_bytes) const
		{
			size_t const fixed = offset < size() ? size() - offset : 0;
			if (num_bytes <= fixed)
				return true;

			/* the rest, or all of it, is extra RAM */
			return _extra && _extra->accessible(offset + fixed, num_bytes - fixed);
		}

	public:

		Ram(addr_t guest_base, Byte_range_ptr const &local_range, Extra_ram *extra = nullptr)
		:
			_guest_base(guest_base), _local_range(local_range.start, local_range.num_bytes),
			_extra(extra)
		{ }

		Ram(Ram const &) = delete;
		Ram &operator = (Ram const &) = delete;

		size_t size() const { return _local_range.num_bytes;  }
		addr_t guest_base() const { return _guest_base;  }
		addr_t local_base() const { return (addr_t)_local_range.start; }

		Byte_range_ptr to_local_range(Byte_range_ptr const &guest_range)
		{
			addr_t const guest_base = (addr_t)guest_range.start;
			addr_t const offset     = guest_base - _guest_base;
			size_t const num_bytes  = guest_range.num_bytes;

			if (guest_base < _guest_base || !num_bytes || !_accessible(offset, num_bytes))
				throw Vmm::Exception("Invalid guest physical address: ",
				                     Genode::Hex(guest_base), " size: ", Genode::Hex(guest_range.num_bytes));

			return {_local_range.start + offset, guest_range.num_bytes};
		}
};

#endif /* _SRC__SERVER__VMM__RAM_H_ */
