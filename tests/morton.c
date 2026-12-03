/** @file Unit tests of the Morton code, src/morton.c: the functions for a
 *  word at each width against a move of each bit, the numbers of each
 *  length against their bits, the inverses, and the numbers of the
 *  Moser-de Bruijn sequence.
 */
#include <stdint.h>
#include <string.h>

#include "../src/morton.h"
#include "check.h"

/* The longest number of the tests, in limbs. */
enum { LIMBS = 33 };

static uint64_t
next (uint64_t *state)
{
	uint64_t z = (*state += UINT64_C(0x9e3779b97f4a7c15));
	z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
	z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
	return z ^ (z >> 31);
}

/* Returns bit @p i of the number at @p n. */
static unsigned
bit (uint64_t const *n,
     size_t          i)
{
	return n[i >> 6] >> (i & 63U) & 1U;
}

/* Each function for a word at each width against a move of each bit: bit
 * 2j of a group goes to bit j of the group, and bit 2j + 1 to bit j of the
 * high half of the group.
 */
static void
check_words (void)
{
	uint64_t state = 1;
	for (unsigned bits = 2; bits <= 64; bits <<= 1) {
		for (unsigned k = 0; k < 1000; ++k) {
			uint64_t const d = next(&state);
			uint64_t want = 0;
			for (unsigned p = 0; p < 64; ++p) {
				unsigned const j = p % bits;
				unsigned const to = p - j + (j & 1U ? bits / 2 : 0) + j / 2;
				want |= (d >> p & 1U) << to;
			}
			uint64_t const split = morton_word_deinterleave(d, bits);
			CHECK(split == want);
			CHECK(morton_word_interleave(split, bits) == d);
		}
	}
}

/* The code of numbers of each length against their bits, and each
 * function as the inverse of the other.
 */
static void
check_numbers (void)
{
	static size_t const lengths[] = { 1, 2, 3, 5, 8, 16, LIMBS };
	uint64_t state = 2;
	for (size_t l = 0; l < sizeof lengths / sizeof lengths[0]; ++l) {
		size_t const len = lengths[l];
		for (unsigned k = 0; k < 20; ++k) {
			uint64_t x[LIMBS];
			uint64_t y[LIMBS];
			uint64_t z[2 * LIMBS];
			for (size_t i = 0; i < len; ++i) {
				x[i] = next(&state);
				y[i] = next(&state);
			}
			morton_interleave(z, x, y, len);
			unsigned wrong = 0;
			for (size_t i = 0; i < 64 * len; ++i)
				wrong += bit(z, 2 * i) != bit(x, i) || bit(z, 2 * i + 1) != bit(y, i);
			CHECK(!wrong);
			uint64_t even[LIMBS];
			uint64_t odd[LIMBS];
			morton_deinterleave(even, odd, z, len);
			CHECK(!memcmp(even, x, len * sizeof *x) && !memcmp(odd, y, len * sizeof *y));
			for (size_t i = 0; i < 2 * len; ++i)
				z[i] = next(&state);
			uint64_t back[2 * LIMBS];
			morton_deinterleave(even, odd, z, len);
			morton_interleave(back, even, odd, len);
			CHECK(!memcmp(back, z, 2 * len * sizeof *z));
		}
	}
}

/* The code of x and 0 is M(x), the number of the Moser-de Bruijn sequence
 * whose base-4 digits are the binary digits of x, and the code of x and y
 * is M(x) + 2 M(y): with the bits of x labeled 3210 and the bits of y dcba,
 * the code is d3c2b1a0.
 */
static void
check_sequence (void)
{
	static uint64_t const mdb[] = {
		0, 1, 4, 5, 16, 17, 20, 21, 64, 65, 68, 69, 80, 81, 84, 85,
	};
	uint64_t const zero = 0;
	uint64_t z[2];
	for (uint64_t x = 0; x < sizeof mdb / sizeof mdb[0]; ++x) {
		morton_interleave(z, &x, &zero, 1);
		CHECK(z[0] == mdb[x] && !z[1]);
		for (uint64_t y = 0; y < sizeof mdb / sizeof mdb[0]; ++y) {
			morton_interleave(z, &x, &y, 1);
			CHECK(z[0] == mdb[x] + 2 * mdb[y] && !z[1]);
		}
	}
	uint64_t const x = 0xa;
	uint64_t const y = 0x6;
	uint64_t const ones = UINT64_MAX;
	morton_interleave(z, &x, &y, 1);
	CHECK(z[0] == 0x6c && !z[1]);
	morton_interleave(z, &ones, &zero, 1);
	CHECK(z[0] == UINT64_C(0x5555555555555555) && z[1] == UINT64_C(0x5555555555555555));
	morton_interleave(z, &zero, &ones, 1);
	CHECK(z[0] == UINT64_C(0xaaaaaaaaaaaaaaaa) && z[1] == UINT64_C(0xaaaaaaaaaaaaaaaa));
}

int
main (void)
{
	check_words();
	check_numbers();
	check_sequence();
	return check_report("morton");
}
