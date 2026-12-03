/** @file bfft.c
 *
 * The binary transforms of the bfft experiments (bfft.h). A number of up
 * to 64 bits is one word, and a pass of a transform splits each group of
 * bits of the word with a few exchanges of bits. A wider number is split
 * into its even bits and its odd bits limb by limb, down to one limb, and
 * a pass of it writes the split at the scratch of the caller.
 */
#include <stdbit.h>
#include <stddef.h>
#include <stdint.h>

#include "bfft.h"
#include "compat.h"

/* lows[i]: the low half of each group of 2^(i+1) bits of a word. */
static uint64_t const bfft_lows[] = {
	UINT64_C(0x5555555555555555), UINT64_C(0x3333333333333333),
	UINT64_C(0x0f0f0f0f0f0f0f0f), UINT64_C(0x00ff00ff00ff00ff),
	UINT64_C(0x0000ffff0000ffff), UINT64_C(0x00000000ffffffff),
};

/* moves[i]: the bits that the step i of a split exchanges with the bits
 * 2^i above them. The steps 0 to log2(bits) - 2 move the even bits of each
 * group of bits bits to the low half of the group, and the odd bits to its
 * high half.
 */
static uint64_t const bfft_moves[] = {
	UINT64_C(0x2222222222222222), UINT64_C(0x0c0c0c0c0c0c0c0c),
	UINT64_C(0x00f000f000f000f0), UINT64_C(0x0000ff000000ff00),
	UINT64_C(0x00000000ffff0000),
};

/* Exchanges the bits of @p d that @p mask selects with the bits @p shift
 * above them.
 */
static const_inline uint64_t
bfft_swap (uint64_t d,
           uint64_t mask,
           unsigned shift)
{
	uint64_t const t = (d ^ d >> shift) & mask;
	return d ^ t ^ t << shift;
}

/* Moves the even bits of each group of @p bits bits of @p d to the low half
 * of the group, and its odd bits to the high half.
 */
static uint64_t
bfft_split (uint64_t d,
            unsigned bits)
{
	for (unsigned i = 0; 4U << i <= bits; ++i)
		d = bfft_swap(d, bfft_moves[i], 1U << i);
	return d;
}

/* The inverse of bfft_split(). */
static uint64_t
bfft_join (uint64_t d,
           unsigned bits)
{
	for (unsigned i = stdc_trailing_zeros(bits) - 1U; i--; )
		d = bfft_swap(d, bfft_moves[i], 1U << i);
	return d;
}

/* enc of the word @p d of @p bits bits. Each pass keeps the even bits xor
 * the odd bits above the passes before it, and the next pass takes the odd
 * bits.
 */
static uint64_t
bfft_enc_word (uint64_t d,
               unsigned bits)
{
	uint64_t ret = 0;
	unsigned at = 0;
	for (unsigned half = bits >> 1; half; half >>= 1) {
		uint64_t const split = bfft_split(d, half << 1);
		d = split >> half;
		ret |= ((split ^ d) & ((UINT64_C(1) << half) - 1U)) << at;
		at += half;
	}
	return ret | d << at;
}

/* dec of the word @p f of @p bits bits. Its highest bit is the odd bit of
 * the last pass of enc, and each pass back joins the even bits and the odd
 * bits of the pass of enc before.
 */
static uint64_t
bfft_dec_word (uint64_t f,
               unsigned bits)
{
	uint64_t d = f >> (bits - 1U);
	for (unsigned half = 1; half < bits; half <<= 1) {
		uint64_t const even = (f >> (bits - 2U * half) ^ d) & ((UINT64_C(1) << half) - 1U);
		d = bfft_join(even | d << half, half << 1);
	}
	return d;
}

/* reenc of the word @p d of @p bits bits. Each pass splits each group of
 * its width and xors the high half of the group into its low half.
 */
static uint64_t
bfft_reenc_word (uint64_t d,
                 unsigned bits)
{
	for (unsigned half = bits >> 1; half; half >>= 1) {
		d = bfft_split(d, half << 1);
		d ^= d >> half & bfft_lows[stdc_trailing_zeros(half)];
	}
	return d;
}

/* The bits of the word @p d of @p bits bits in the reverse order. */
static uint64_t
bfft_rev_word (uint64_t d,
               unsigned bits)
{
	for (unsigned i = 0; 2U << i <= bits; ++i)
		d = (d & bfft_lows[i]) << (1U << i) | (d >> (1U << i) & bfft_lows[i]);
	return d;
}

/* Splits the @p limbs limbs at @p n, a power of two from 2, into their
 * even bits, in the low half of the limbs, and their odd bits, in the high
 * half, by way of the @p limbs limbs at @p split. Then the function xors
 * the high half into the low half.
 */
static void
bfft_pass (uint64_t *n,
           size_t    limbs,
           uint64_t *split)
{
	size_t const half = limbs >> 1;
	for (size_t i = 0; i < half; ++i) {
		uint64_t const low = bfft_split(n[2 * i], 64);
		uint64_t const high = bfft_split(n[2 * i + 1], 64);
		split[i] = (uint32_t)low | high << 32;
		split[half + i] = low >> 32 | (high & UINT64_C(0xffffffff00000000));
	}
	for (size_t i = 0; i < half; ++i) {
		n[i] = split[i] ^ split[half + i];
		n[half + i] = split[half + i];
	}
}

/* The inverse of bfft_pass(): the even bits are the low half xor the high
 * half, and each two limbs of the number join a limb of the even bits and
 * a limb of the odd bits.
 */
static void
bfft_unpass (uint64_t *n,
             size_t    limbs,
             uint64_t *split)
{
	size_t const half = limbs >> 1;
	for (size_t i = 0; i < half; ++i) {
		split[i] = n[i] ^ n[half + i];
		split[half + i] = n[half + i];
	}
	for (size_t i = 0; i < half; ++i) {
		uint64_t const even = split[i];
		uint64_t const odd = split[half + i];
		n[2 * i] = bfft_join((uint32_t)even | odd << 32, 64);
		n[2 * i + 1] = bfft_join(even >> 32 | (odd & UINT64_C(0xffffffff00000000)), 64);
	}
}

/* enc of the @p limbs limbs at @p n, a power of two from 2: a pass, then
 * enc of the high half.
 */
static void
bfft_enc_limbs (uint64_t *n,
                size_t    limbs,
                uint64_t *scratch)
{
	for (; limbs > 1; limbs >>= 1) {
		bfft_pass(n, limbs, scratch);
		n += limbs >> 1;
	}
	n[0] = bfft_enc_word(n[0], 64);
}

/* dec of the @p limbs limbs at @p n, a power of two from 2: dec of the
 * highest limb, which enc reached last, and then the passes of enc back.
 */
static void
bfft_dec_limbs (uint64_t *n,
                size_t    limbs,
                uint64_t *scratch)
{
	n[limbs - 1] = bfft_dec_word(n[limbs - 1], 64);
	for (size_t block = 2; block <= limbs; block <<= 1)
		bfft_unpass(n + limbs - block, block, scratch);
}

/* reenc of the @p limbs limbs at @p n, a power of two from 2: a pass, then
 * reenc of each half, as passes over blocks of fewer limbs and reenc of
 * each limb.
 */
static void
bfft_reenc_limbs (uint64_t *n,
                  size_t    limbs,
                  uint64_t *scratch)
{
	for (size_t block = limbs; block > 1; block >>= 1)
		for (size_t at = 0; at < limbs; at += block)
			bfft_pass(n + at, block, scratch);
	for (size_t i = 0; i < limbs; ++i)
		n[i] = bfft_reenc_word(n[i], 64);
}

/* The bits of the @p limbs limbs at @p n, a power of two from 2, in the
 * reverse order.
 */
static void
bfft_rev_limbs (uint64_t *n,
                size_t    limbs,
                uint64_t *scratch)
{
	(void)scratch;
	for (size_t i = 0; i < limbs >> 1; ++i) {
		uint64_t const low = bfft_rev_word(n[i], 64);
		n[i] = bfft_rev_word(n[limbs - 1 - i], 64);
		n[limbs - 1 - i] = low;
	}
}

void
bfft_enc (uint64_t *n,
          size_t    bits,
          uint64_t *scratch)
{
	if (bits <= 64U)
		n[0] = bfft_enc_word(n[0], (unsigned)bits);
	else
		bfft_enc_limbs(n, bits >> 6U, scratch);
}

void
bfft_dec (uint64_t *n,
          size_t    bits,
          uint64_t *scratch)
{
	if (bits <= 64U)
		n[0] = bfft_dec_word(n[0], (unsigned)bits);
	else
		bfft_dec_limbs(n, bits >> 6U, scratch);
}

void
bfft_reenc (uint64_t *n,
            size_t    bits,
            uint64_t *scratch)
{
	if (bits <= 64U)
		n[0] = bfft_reenc_word(n[0], (unsigned)bits);
	else
		bfft_reenc_limbs(n, bits >> 6U, scratch);
}

void
bfft_rev (uint64_t *n,
          size_t    bits,
          uint64_t *scratch)
{
	if (bits <= 64U)
		n[0] = bfft_rev_word(n[0], (unsigned)bits);
	else
		bfft_rev_limbs(n, bits >> 6U, scratch);
}
