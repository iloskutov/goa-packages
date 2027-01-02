/*
 * \brief  Host test of src/mem_blocks.h
 * \author Ivan Loskutov
 * \date   2027-01-02
 *
 *   c++ -std=c++20 -Wall -Wextra -fsanitize=address,undefined -Isrc test/test_mem_blocks.cc && ./a.out
 */

/*
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#include <cstdio>
#include <mem_blocks.h>

using Vmm::Mem_blocks;
using State = Mem_blocks::State;

static int failures = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

enum : uint64_t { MB = 1 << 20, BASE = 0x80000000, BLOCK = 4*MB };

int main()
{
	Mem_blocks b { BASE, 768*MB, BLOCK };
	CHECK(b.count == 192 && b.plugged() == 0 && b.size() == 768*MB);

	auto valid = [&] (uint64_t addr, uint64_t num) {
		return b.with_range(addr, num, [] (auto) { }); };

	/* requests of a guest that behaves */
	CHECK( valid(BASE, 1));
	CHECK( valid(BASE, 192));
	CHECK( valid(BASE + 191*BLOCK, 1));

	/* and of one that does not */
	CHECK(!valid(BASE, 0));
	CHECK(!valid(BASE, 193));
	CHECK(!valid(BASE, ~0ull));
	CHECK(!valid(BASE + 191*BLOCK, 2));
	CHECK(!valid(BASE + 192*BLOCK, 1));
	CHECK(!valid(BASE + 4096, 1));
	CHECK(!valid(BASE - BLOCK, 1));
	CHECK(!valid(0, 1));
	CHECK(!valid(~0ull, 1));
	CHECK(!valid(~0ull - BLOCK + 1, 65535));

	/* state of a range */
	for (unsigned i = 10; i < 20; i++) b.set(i, true);
	CHECK(b.plugged() == 10);
	CHECK(b.state({ 10, 10 }) == State::PLUGGED);
	CHECK(b.state({ 20, 10 }) == State::UNPLUGGED);
	CHECK(b.state({ 15, 10 }) == State::MIXED);

	/* twice the same counts once, out of range not at all */
	b.set(10, true); b.set(192, true); b.set(~0u, true);
	CHECK(b.plugged() == 10);
	b.set(10, false); b.set(10, false);
	CHECK(b.plugged() == 9 && !b.plugged(10) && b.plugged(11) && !b.plugged(192));

	/* buffers of the guest's devices */
	CHECK( b.accessible(11*BLOCK, 1));
	CHECK( b.accessible(11*BLOCK, 9*BLOCK));
	CHECK( b.accessible(12*BLOCK - 1, 2));
	CHECK( b.accessible(20*BLOCK - 4096, 4096));
	CHECK(!b.accessible(20*BLOCK - 4096, 4097));
	CHECK(!b.accessible(11*BLOCK - 1, 2));
	CHECK(!b.accessible(11*BLOCK, 0));
	CHECK(!b.accessible(192*BLOCK, 1));
	CHECK(!b.accessible(11*BLOCK, ~0ull));
	b.set(191, true);
	CHECK( b.accessible(192*BLOCK - 4096, 4096));
	CHECK(!b.accessible(192*BLOCK - 4096, 4097));

	/* more blocks than there is room for */
	CHECK(Mem_blocks(BASE, 1ull << 40, BLOCK).count == Mem_blocks::MAX);

	printf("test_mem_blocks: %d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
