/** @file Unit tests of the binary transforms, src/bfft.c: against the
 *  tables and the outputs of the functions of the bfft experiments, and
 *  against a transform of each bit on its own, at each width.
 */
#include <stdbit.h>
#include <stdint.h>
#include <string.h>

#include "../src/bfft.h"
#include "check.h"

/* The widest number that the tests compare with the transform of each
 * bit, in limbs. */
enum { LIMBS = 64 };

/* A number of the tests. */
struct number {
	uint64_t limb[LIMBS];
};

/* The scratch of the transforms. */
static uint64_t scratch[1 << 14];

static uint64_t
next (uint64_t *state)
{
	uint64_t z = (*state += UINT64_C(0x9e3779b97f4a7c15));
	z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
	z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
	return z ^ (z >> 31);
}

static unsigned
bit (struct number const *n,
     unsigned             i)
{
	return n->limb[i >> 6] >> (i & 63U) & 1U;
}

static void
put (struct number *n,
     unsigned       i,
     unsigned       b)
{
	n->limb[i >> 6] |= (uint64_t)b << (i & 63U);
}

/* A pseudorandom number of @p bits bits. */
static struct number
sample (uint64_t *state,
        unsigned  bits)
{
	struct number n = {};
	for (unsigned i = 0; i < bits; i += 64)
		n.limb[i >> 6] = next(state) >> (bits - i < 64 ? 64 - (bits - i) : 0);
	return n;
}

/* enc of each bit on its own: the even bits xor the odd bits, and enc of
 * the odd bits above them.
 */
static struct number
enc_bits (struct number const *n,
          unsigned             bits)
{
	struct number ret = {};
	struct number odd = *n;
	unsigned at = 0;
	for (unsigned half = bits >> 1; half; half >>= 1) {
		struct number next = {};
		for (unsigned i = 0; i < half; ++i) {
			put(&ret, at + i, bit(&odd, 2 * i) ^ bit(&odd, 2 * i + 1));
			put(&next, i, bit(&odd, 2 * i + 1));
		}
		odd = next;
		at += half;
	}
	put(&ret, at, bit(&odd, 0));
	return ret;
}

/* reenc of each bit on its own: bit i is the xor of the bits j whose index
 * has a 1 bit wherever the index i, reversed in log2(bits) bits, has one.
 */
static struct number
reenc_bits (struct number const *n,
            unsigned             bits)
{
	unsigned const width = stdc_trailing_zeros(bits);
	struct number ret = {};
	for (unsigned i = 0; i < bits; ++i) {
		unsigned r = 0;
		for (unsigned k = 0; k < width; ++k)
			r |= (i >> k & 1U) << (width - 1 - k);
		unsigned x = 0;
		for (unsigned j = 0; j < bits; ++j)
			x ^= (j & r) == r ? bit(n, j) : 0;
		put(&ret, i, x);
	}
	return ret;
}

static struct number
rev_bits (struct number const *n,
          unsigned             bits)
{
	struct number ret = {};
	for (unsigned i = 0; i < bits; ++i)
		put(&ret, bits - 1 - i, bit(n, i));
	return ret;
}

static bool
same (struct number const *a,
      struct number const *b)
{
	return !memcmp(a, b, sizeof *a);
}

/* The transforms of a number of up to 64 bits. */
static uint64_t
word (bfft_fn  *fn,
      uint64_t  d,
      unsigned  bits)
{
	struct number n = { { d } };
	fn(n.limb, bits, scratch);
	return n.limb[0];
}

/* The tables of bfft_enc_2(), bfft_enc_4() and bfft_enc_8() of the bfft
 * experiments, and their bfft_reenc_4() and bfft_reenc_8().
 */
static void
check_tables (void)
{
	static uint8_t const lut_0[] = {
		0x00, 0x01, 0x24, 0x25, 0x08, 0x09, 0x2c, 0x2d,
		0x52, 0x53, 0x76, 0x77, 0x5a, 0x5b, 0x7e, 0x7f
	};
	static uint8_t const lut_1[] = {
		0x00, 0x04, 0x11, 0x15, 0x02, 0x06, 0x13, 0x17,
		0xe8, 0xec, 0xf9, 0xfd, 0xea, 0xee, 0xfb, 0xff
	};
	for (unsigned d = 0; d < 4; ++d)
		CHECK(word(bfft_enc, d, 2) == (0xb4U >> (d << 1) & 3U));
	for (unsigned d = 0; d < 16; ++d) {
		uint64_t const f = UINT64_C(0x89dcabfe67324510) >> (d << 2) & 15U;
		CHECK(word(bfft_enc, d, 4) == f);
		CHECK(word(bfft_reenc, d, 4) == ((f & 0xcU) | (0xb4U >> ((f & 3U) << 1) & 3U)));
	}
	/* The example of bfft.h of the experiments: 0b0101 is 0b0011. */
	CHECK(word(bfft_enc, 5, 4) == 3);
	for (unsigned d = 0; d < 256; ++d) {
		unsigned const x = d & 0x69U;
		unsigned const y = d ^ x;
		unsigned const f = lut_0[(x ^ x >> 4) & 15U] ^ lut_1[(y ^ y >> 4) & 15U];
		unsigned const re4 = (word(bfft_enc, f & 15U, 4) & 0xcU) |
		                     (0xb4U >> ((word(bfft_enc, f & 15U, 4) & 3U) << 1) & 3U);
		CHECK(word(bfft_enc, d, 8) == f);
		CHECK(word(bfft_reenc, d, 8) ==
		      ((f & 0xc0U) | re4 | (0xb4U >> ((f >> 4 & 3U) << 1) & 3U) << 4));
	}
}

/* Outputs of fft16_re_hex and the other programs of the bfft experiments,
 * and of a model of the transforms for 128 and 256 bits.
 */
static void
check_outputs (void)
{
	static struct {
		unsigned bits;
		uint64_t d, enc, reenc, rev;
	} const words[] = {
		{ 16, 23745, 30401, 26353, 33594 },
		{ 16, 51467, 56370, 56353, 53395 },
		{ 32, 1703865447, 1890056526, 1624888164, 3862393254 },
		{ 32, 3506550201, 2860601787, 3137224887, 2645393547 },
		{ 64, UINT64_C(17911839290282890590), UINT64_C(10547839552537829885),
		  UINT64_C(10753763357268312989), UINT64_C(8838961741330499871) },
		{ 64, UINT64_C(14072917602864530048), UINT64_C(13828813404915156760),
		  UINT64_C(12148366855705004838), UINT64_C(90256753447449283) },
	};
	for (size_t i = 0; i < sizeof words / sizeof words[0]; ++i) {
		CHECK(word(bfft_enc, words[i].d, words[i].bits) == words[i].enc);
		CHECK(word(bfft_reenc, words[i].d, words[i].bits) == words[i].reenc);
		CHECK(word(bfft_rev, words[i].d, words[i].bits) == words[i].rev);
	}
	/* d, enc, dec, reenc and rev of d. */
	static struct {
		unsigned      bits;
		struct number n[5];
	} const wide[] = {
		{ 128, {
			{ { UINT64_C(0x8796a5b4c3d2e1f0), UINT64_C(0x0f1e2d3c4b5a6978) } },
			{ { UINT64_C(0x0550affaaffa0550), UINT64_C(0x4000ffff0f0ff0f0) } },
			{ { UINT64_C(0x53ca910858c29aff), UINT64_C(0x431581d8481d8a2f) } },
			{ { UINT64_C(0x6000000068800000), UINT64_C(0x4000800048000000) } },
			{ { UINT64_C(0x1e965ad23cb478f0), UINT64_C(0x0f874bc32da569e1) } },
		} },
		{ 256, {
			{ { UINT64_C(0x8796a5b4c3d2e1f0), UINT64_C(0x0f1e2d3c4b5a6978),
			    UINT64_C(0xfedcba9876543210), UINT64_C(0x0123456789abcdef) } },
			{ { UINT64_C(0x0550affaaffa0550), UINT64_C(0x14bebe1414bebe14),
			    UINT64_C(0x33cc33cc0f0ff0f0), UINT64_C(0x3c0000000000ffff) } },
			{ { UINT64_C(0x5f39a134a40d5af0), UINT64_C(0x4c2942db48e2461f),
			    UINT64_C(0x2f76d1742b422ab0), UINT64_C(0x3c66329b3852365f) } },
			{ { UINT64_C(0x18808000c0000000), UINT64_C(0x18c0000000000000),
			    UINT64_C(0x1c40c00000000000), UINT64_C(0x2c00000040000000) } },
			{ { UINT64_C(0xf7b3d591e6a2c480), UINT64_C(0x084c2a6e195d3b7f),
			    UINT64_C(0x1e965ad23cb478f0), UINT64_C(0x0f874bc32da569e1) } },
		} },
	};
	for (size_t i = 0; i < sizeof wide / sizeof wide[0]; ++i) {
		bfft_fn *const fn[] = { bfft_enc, bfft_dec, bfft_reenc, bfft_rev };
		for (size_t k = 0; k < 4; ++k) {
			struct number n = wide[i].n[0];
			fn[k](n.limb, wide[i].bits, scratch);
			CHECK(same(&n, &wide[i].n[k + 1]));
		}
	}
}

/* Each transform at each width against the transform of each bit. */
static void
check_widths (void)
{
	uint64_t state = 1;
	for (unsigned bits = 2; bits <= 64 * LIMBS; bits <<= 1) {
		for (unsigned k = 0; k < (bits <= 256 ? 300 : 4); ++k) {
			struct number const n = sample(&state, bits);
			struct number e = n;
			bfft_enc(e.limb, bits, scratch);
			struct number const want = enc_bits(&n, bits);
			CHECK(same(&e, &want));
			bfft_dec(e.limb, bits, scratch);
			CHECK(same(&e, &n));
			struct number d = n;
			bfft_dec(d.limb, bits, scratch);
			bfft_enc(d.limb, bits, scratch);
			CHECK(same(&d, &n));
			struct number r = n;
			bfft_reenc(r.limb, bits, scratch);
			struct number const moebius = reenc_bits(&n, bits);
			CHECK(same(&r, &moebius));
			bfft_reenc(r.limb, bits, scratch);
			CHECK(same(&r, &n));
			struct number v = n;
			bfft_rev(v.limb, bits, scratch);
			struct number const reversed = rev_bits(&n, bits);
			CHECK(same(&v, &reversed));
		}
	}
}

/* A number of 2^20 bits: dec inverts enc, and reenc and rev are their own
 * inverses.
 */
static void
check_huge (void)
{
	enum { BITS = 1 << 20, HUGE = BITS / 64 };
	static uint64_t n[HUGE];
	static uint64_t copy[HUGE];
	uint64_t state = 3;
	for (size_t i = 0; i < HUGE; ++i)
		n[i] = next(&state);
	memcpy(copy, n, sizeof n);
	bfft_fn *const there[] = { bfft_enc, bfft_reenc, bfft_rev };
	bfft_fn *const back[] = { bfft_dec, bfft_reenc, bfft_rev };
	for (size_t k = 0; k < 3; ++k) {
		there[k](n, BITS, scratch);
		CHECK(memcmp(n, copy, sizeof n));
		back[k](n, BITS, scratch);
		CHECK(!memcmp(n, copy, sizeof n));
	}
}

int
main (void)
{
	check_tables();
	check_outputs();
	check_widths();
	check_huge();
	return check_report("bfft");
}
