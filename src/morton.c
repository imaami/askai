/** @file morton.c
 *
 * The Morton code (morton.h). A word splits into its even bits and its odd
 * bits with a few exchanges of bits, and the same exchanges in the reverse
 * order join them again. A number splits limb by limb: the even bits of two
 * limbs of the code make a limb of x, and their odd bits a limb of y.
 */
#include <stdbit.h>
#include <stddef.h>
#include <stdint.h>

#include "compat.h"
#include "morton.h"

/* moves[i]: the bits that the step i of a split exchanges with the bits
 * 2^i above them. The steps 0 to log2(bits) - 2 move the even bits of each
 * group of bits bits to the low half of the group, and the odd bits to its
 * high half.
 */
static uint64_t const morton_moves[] = {
	UINT64_C(0x2222222222222222), UINT64_C(0x0c0c0c0c0c0c0c0c),
	UINT64_C(0x00f000f000f000f0), UINT64_C(0x0000ff000000ff00),
	UINT64_C(0x00000000ffff0000),
};

/* Exchanges the bits of @p d that @p mask selects with the bits @p shift
 * above them.
 */
static const_inline uint64_t
morton_swap (uint64_t d,
             uint64_t mask,
             unsigned shift)
{
	uint64_t const t = (d ^ d >> shift) & mask;
	return d ^ t ^ t << shift;
}

uint64_t
morton_word_interleave (uint64_t d,
                        unsigned bits)
{
	for (unsigned i = stdc_trailing_zeros(bits) - 1U; i--; )
		d = morton_swap(d, morton_moves[i], 1U << i);
	return d;
}

uint64_t
morton_word_deinterleave (uint64_t d,
                          unsigned bits)
{
	for (unsigned i = 0; 4U << i <= bits; ++i)
		d = morton_swap(d, morton_moves[i], 1U << i);
	return d;
}

void
morton_interleave (uint64_t       *z,
                   uint64_t const *x,
                   uint64_t const *y,
                   size_t          len)
{
	for (size_t i = 0; i < len; ++i) {
		z[2 * i] = morton_word_interleave((uint32_t)x[i] | y[i] << 32, 64);
		z[2 * i + 1] = morton_word_interleave(x[i] >> 32 | y[i] >> 32 << 32, 64);
	}
}

void
morton_deinterleave (uint64_t       *x,
                     uint64_t       *y,
                     uint64_t const *z,
                     size_t          len)
{
	for (size_t i = 0; i < len; ++i) {
		uint64_t const low = morton_word_deinterleave(z[2 * i], 64);
		uint64_t const high = morton_word_deinterleave(z[2 * i + 1], 64);
		x[i] = (uint32_t)low | high << 32;
		y[i] = low >> 32 | high >> 32 << 32;
	}
}
