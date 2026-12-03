/** @file bfft.c
 *
 * The binary transforms of the bfft experiments (bfft.h). A number of up
 * to 64 bits is one word, and a pass of a transform splits each group of
 * bits of the word into its even bits and its odd bits (morton.h). A wider
 * number is split limb by limb, down to one limb, and a pass of it writes
 * the split at the scratch of the caller.
 */
#include <stdbit.h>
#include <stddef.h>
#include <stdint.h>

#include "bfft.h"
#include "compat.h"
#include "morton.h"

/* lows[i]: the low half of each group of 2^(i+1) bits of a word. */
static uint64_t const bfft_lows[] = {
	UINT64_C(0x5555555555555555), UINT64_C(0x3333333333333333),
	UINT64_C(0x0f0f0f0f0f0f0f0f), UINT64_C(0x00ff00ff00ff00ff),
	UINT64_C(0x0000ffff0000ffff), UINT64_C(0x00000000ffffffff),
};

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
		uint64_t const split = morton_word_deinterleave(d, half << 1);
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
		d = morton_word_interleave(even | d << half, half << 1);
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
		d = morton_word_deinterleave(d, half << 1);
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
	morton_deinterleave(split, split + half, n, half);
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
	morton_interleave(n, split, split + half, half);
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
