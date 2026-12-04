/*
 * \brief  Reserved address space, committed and decommitted piecewise
 * \date   2026-11-29
 *
 * SPDX-License-Identifier: MIT
 *
 * Genode's libc backs an anonymous mmap with memory at once and lacks
 * MAP_FIXED and mprotect. Programs like Ladybird reserve large ranges of
 * address space (mmap with PROT_NONE), make parts of them memory later
 * (mprotect, or mmap with MAP_FIXED), and give parts back (mmap with
 * PROT_NONE and MAP_FIXED). Here, a reservation is a region map of its own
 * (a managed dataspace) attached to the address space of the component, and
 * committed memory are RAM dataspaces attached to that region map.
 *
 * Memory can only be given back in whole dataspaces: what is given back of a
 * dataspace in part is zeroed instead. Pages of a reservation never fault
 * in, so memory is committed in steps of GRANULE, which may make more of the
 * reservation accessible than asked for.
 */

/* libc includes */
#include <errno.h>
#include <pthread.h>
#include <string.h>
#include <sys/mman.h>

/* Genode includes */
#include <base/env.h>
#include <base/log.h>
#include <region_map/client.h>
#include <rm_session/connection.h>

#include <map>

#include <inproc_unix.h>
#include "internal.h"

extern "C" {
	int __real_mprotect(void *, size_t, int);
	int __real_madvise(void *, size_t, int);
}

using namespace Genode;

namespace {

enum : size_t { PAGE = 4096, GRANULE = 64*1024 };

struct Extent { Ram_dataspace_capability ds; size_t size; };

struct Reservation
{
	addr_t                    base;
	size_t                    size;
	Capability<Region_map>    rm_cap;
	Region_map_client         rm;
	std::map<size_t, Extent>  extents { };   /* by offset */

	Reservation(addr_t base, size_t size, Capability<Region_map> cap)
	: base(base), size(size), rm_cap(cap), rm(cap) { }
};

Env           *env;
Rm_connection *rm_connection;

pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;

struct Guard
{
	Guard()  { pthread_mutex_lock(&mutex); }
	~Guard() { pthread_mutex_unlock(&mutex); }
};

std::map<addr_t, Reservation *> *reservations;


size_t align_up(size_t v, size_t a)   { return (v + a - 1) & ~(a - 1); }
size_t align_down(size_t v, size_t a) { return v & ~(a - 1); }


/* the reservation that holds [addr, addr + len), with the lock held */
Reservation *lookup(addr_t addr, size_t len)
{
	if (!reservations || reservations->empty()) return nullptr;
	auto it = reservations->upper_bound(addr);
	if (it == reservations->begin()) return nullptr;
	--it;
	Reservation &r = *it->second;
	if (addr < r.base || addr + len > r.base + r.size) return nullptr;
	return &r;
}


/* the extent that covers 'offset', or end */
std::map<size_t, Extent>::iterator extent_at(Reservation &r, size_t offset)
{
	auto it = r.extents.upper_bound(offset);
	if (it == r.extents.begin()) return r.extents.end();
	--it;
	return (offset < it->first + it->second.size) ? it : r.extents.end();
}


bool attach(Reservation &r, size_t offset, size_t size)
{
	Ram_dataspace_capability ds { };
	bool ok = false;
	env->ram().try_alloc(size).with_result(
		[&] (Ram::Allocation &a) { a.deallocate = false; ds = a.cap; ok = true; },
		[&] (Ram::Error) { });
	if (!ok) {
		error("inproc_unix: out of RAM for ", size, " bytes of a reservation");
		return false;
	}

	for (unsigned attempt = 0; attempt < 64; attempt++) {
		bool retry = false, attached = false;
		r.rm.attach(ds, { .size = size, .offset = 0, .use_at = true,
		                  .at = offset, .executable = false, .writeable = true }).with_result(
			[&] (Region_map::Range) { attached = true; },
			[&] (Region_map::Attach_error e) {
				switch (e) {
				case Region_map::Attach_error::OUT_OF_RAM:
					rm_connection->upgrade_ram(64*1024); retry = true; break;
				case Region_map::Attach_error::OUT_OF_CAPS:
					rm_connection->upgrade_caps(8); retry = true; break;
				default:
					error("inproc_unix: attach in reservation failed at ", Hex(offset));
				}
			});
		if (attached) {
			r.extents[offset] = Extent { ds, size };
			return true;
		}
		if (!retry) break;
	}
	env->ram().free(ds, size);
	return false;
}


/* make [offset, offset + len) memory, with the lock held */
bool commit(Reservation &r, size_t offset, size_t len)
{
	size_t const start = align_down(offset, GRANULE);
	size_t const end   = align_up(offset + len, GRANULE) < r.size
	                   ? align_up(offset + len, GRANULE) : r.size;

	size_t pos = start;
	while (pos < end) {
		auto it = extent_at(r, pos);
		if (it != r.extents.end()) { pos = it->first + it->second.size; continue; }

		/* a run of granules without memory, up to the next extent */
		size_t run_end = end;
		auto next = r.extents.upper_bound(pos);
		if (next != r.extents.end() && next->first < run_end) run_end = next->first;

		if (!attach(r, pos, run_end - pos)) return false;
		pos = run_end;
	}
	return true;
}


/* give back [offset, offset + len), with the lock held */
void decommit(Reservation &r, size_t offset, size_t len)
{
	size_t const end = offset + len;
	auto it = r.extents.upper_bound(offset);
	if (it != r.extents.begin()) --it;

	while (it != r.extents.end() && it->first < end) {
		size_t const e_start = it->first, e_end = it->first + it->second.size;
		if (e_end <= offset) { ++it; continue; }

		if (e_start >= offset && e_end <= end) {
			r.rm.detach(e_start);
			env->ram().free(it->second.ds, it->second.size);
			it = r.extents.erase(it);
			continue;
		}
		/* part of a dataspace: keep its memory, with zeros */
		size_t const z_start = e_start > offset ? e_start : offset;
		size_t const z_end   = e_end < end ? e_end : end;
		memset((void *)(r.base + z_start), 0, z_end - z_start);
		++it;
	}
}


void zero_committed(Reservation &r, size_t offset, size_t len)
{
	size_t const end = offset + len;
	auto it = r.extents.upper_bound(offset);
	if (it != r.extents.begin()) --it;
	for (; it != r.extents.end() && it->first < end; ++it) {
		size_t const e_start = it->first, e_end = it->first + it->second.size;
		if (e_end <= offset) continue;
		size_t const z_start = e_start > offset ? e_start : offset;
		size_t const z_end   = e_end < end ? e_end : end;
		memset((void *)(r.base + z_start), 0, z_end - z_start);
	}
}


void *reserve(size_t len)
{
	if (!env) {
		error("inproc_unix: reservation of ", len, " bytes before inproc_unix_init");
		return nullptr;
	}
	size_t const size = align_up(len, PAGE);

	Capability<Region_map> cap = rm_connection->create(size);
	if (!cap.valid()) return nullptr;

	addr_t base = 0;
	bool ok = false;
	Region_map_client rm(cap);
	env->rm().attach(rm.dataspace(), { .size = 0, .offset = 0, .use_at = false,
	                                   .at = 0, .executable = false, .writeable = true }).with_result(
		[&] (Env::Local_rm::Attachment &a) {
			a.deallocate = false; base = (addr_t)a.ptr; ok = true; },
		[&] (Region_map::Attach_error) { });
	if (!ok) {
		error("inproc_unix: no address space for a reservation of ", size, " bytes");
		rm_connection->destroy(cap);
		return nullptr;
	}

	if (!reservations) reservations = new std::map<addr_t, Reservation *>;
	(*reservations)[base] = new Reservation(base, size, cap);
	return (void *)base;
}


void release(Reservation &r)
{
	decommit(r, 0, r.size);
	env->rm().detach(r.base);
	rm_connection->destroy(r.rm_cap);
	reservations->erase(r.base);
	delete &r;
}

} /* anonymous namespace */


void inproc_unix_init(Genode::Env &e)
{
	Guard guard;
	if (env) return;
	env = &e;
	rm_connection = new Rm_connection(e);
}


bool Inproc_unix::reservation_mmap(void *addr, size_t len, int prot, int flags, void **result)
{
	if (!(flags & MAP_ANONYMOUS)) return false;

	Guard guard;

	if (!(flags & MAP_FIXED)) {
		if (prot != PROT_NONE) return false;
		void *base = reserve(len);
		if (!base) { errno = ENOMEM; *result = MAP_FAILED; }
		else *result = base;
		return true;
	}

	Reservation *r = lookup((addr_t)addr, len);
	if (!r) return false;

	size_t const offset = (addr_t)addr - r->base;
	if (prot == PROT_NONE) {
		decommit(*r, offset, len);
	} else {
		/* a new mapping holds zeros */
		zero_committed(*r, offset, len);
		if (!commit(*r, offset, len)) { errno = ENOMEM; *result = MAP_FAILED; return true; }
	}
	*result = addr;
	return true;
}


bool Inproc_unix::reservation_munmap(void *addr, size_t len)
{
	Guard guard;
	Reservation *r = lookup((addr_t)addr, len);
	if (!r) return false;

	if ((addr_t)addr == r->base && len >= r->size) {
		release(*r);
		return true;
	}
	/* the address space of a part stays reserved */
	decommit(*r, (addr_t)addr - r->base, len);
	return true;
}


extern "C" int __wrap_mprotect(void *addr, size_t len, int prot)
{
	{
		Guard guard;
		if (Reservation *r = lookup((addr_t)addr, len)) {
			if (prot != PROT_NONE && !commit(*r, (addr_t)addr - r->base, len)) {
				errno = ENOMEM;
				return -1;
			}
			return 0;
		}
	}
	return __real_mprotect(addr, len, prot);
}


extern "C" int __wrap_madvise(void *addr, size_t len, int advice)
{
	{
		Guard guard;
		if (Reservation *r = lookup((addr_t)addr, len)) {
			if (advice == MADV_DONTNEED)
				zero_committed(*r, (addr_t)addr - r->base, len);
			return 0;
		}
	}
	return __real_madvise(addr, len, advice);
}
