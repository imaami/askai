/**
 * The groups of 1 bits of a number and the events at the gaps between
 * them (collatz.h), read from the limbs with one pass over the groups,
 * and the two operations of a step of a Collatz sequence on limbs.
 */
#include <gmp.h>
#include <stdbit.h>
#include <stdint.h>

#include "collatz.h"

static_assert(COLLATZ_FREE + 1 == COLLATZ_TOUCH
              && COLLATZ_TOUCH + 1 == COLLATZ_CARRY,
              "the events in the order of a shorter gap");

/**
 * Returns the position of the lowest bit of @p n at or above @p pos
 * whose value is not the value of the bits of @p skip: the lowest 1 bit
 * if @p skip is 0, and the lowest 0 bit if @p skip is all 1 bits.
 * Returns the number of bits of the limbs if no such bit is in the limbs.
 */
static inline uint64_t
collatz_scan (mp_srcptr n,
              mp_size_t limbs,
              uint64_t  pos,
              mp_limb_t skip)
{
	uint64_t const end = (uint64_t)limbs * GMP_NUMB_BITS;

	if (pos >= end)
		return end;

	mp_size_t i = (mp_size_t)(pos / GMP_NUMB_BITS);
	mp_limb_t x = (n[i] ^ skip) & (~(mp_limb_t)0 << pos % GMP_NUMB_BITS);

	while (!x) {
		if (++i == limbs)
			return end;
		x = n[i] ^ skip;
	}
	return (uint64_t)i * GMP_NUMB_BITS + stdc_trailing_zeros(x);
}

/**
 * Measures the group of @p n at g->pos. The caller sets g->carried
 * first.
 */
static inline void
collatz_group_measure (struct collatz_group *g,
                       mp_srcptr             n,
                       mp_size_t             limbs)
{
	uint64_t const end = collatz_scan(n, limbs, g->pos, ~(mp_limb_t)0);
	uint64_t const next = collatz_scan(n, limbs, end, 0);

	g->len = end - g->pos;
	g->extra = g->len > 1 || g->carried ? 2 : 1;
	if (next == (uint64_t)limbs * GMP_NUMB_BITS) {
		g->gap = 0;
		g->event = COLLATZ_FREE;
		return;
	}
	g->gap = next - end;

	/* Touch is one event after free, and carry is two. */
	g->event = COLLATZ_FREE + (g->gap <= g->extra) + (g->gap < g->extra);
}

struct collatz_group
collatz_group (mp_srcptr n,
               mp_size_t limbs,
               bool      carried)
{
	struct collatz_group g = {
		.pos     = collatz_scan(n, limbs, 0, 0),
		.event   = COLLATZ_FREE,
		.carried = carried,
	};

	collatz_group_measure(&g, n, limbs);
	return g;
}

bool
collatz_group_next (struct collatz_group *g,
                    mp_srcptr             n,
                    mp_size_t             limbs)
{
	if (!g->gap)
		return false;

	g->pos += g->len + g->gap;
	g->carried = g->event == COLLATZ_CARRY;
	collatz_group_measure(g, n, limbs);
	return true;
}

/*
 * Length: the top bit of the product is the top bit of the highest
 * image.
 *
 * 1 bits: an image that is 2 bits wider than its group is as many
 * 1 bits as the group, and an image that is 1 bit wider is one more.
 * A carry at the gap above an image removes the top bit of the image.
 *
 * Groups: the middle run 1^(L-2) or 1^(L-1) of an image is between two
 * 0 bits. The top bit of an image that is 2 bits wider than its group
 * is above a 0 bit, and it is the lowest bit of a run unless a carry
 * removes it. The lowest bit of an image is 1 when no carry enters. It
 * is the lowest bit of a run above a free gap and in the lowest group;
 * above a touch it is in the run of the top bit below it.
 *
 * Lowest 1 bit: it is in the lowest image that is not 0.
 */
struct collatz_step
collatz_step (mp_srcptr n,
              mp_size_t limbs,
              bool      plus)
{
	enum : uint64_t { NONE = UINT64_MAX };
	struct collatz_step s = {
		.groups = !plus,
		.low    = NONE,
	};
	struct collatz_group g = collatz_group(n, limbs, plus);

	do {
		bool const relay = g.len == 1 && g.event == COLLATZ_CARRY;

		s.tally[COLLATZ_TALLY_ONES] += g.len;
		s.tally[COLLATZ_TALLY_GROUPS]++;
		s.tally[COLLATZ_TALLY_LONE] += g.len == 1;
		s.tally[COLLATZ_TALLY_RELAY] += relay;
		if (g.gap)
			s.tally[g.event]++;

		s.ones += g.extra == 1;
		s.groups += g.len + g.carried > 2;
		s.groups += g.extra == 2 && g.event != COLLATZ_CARRY;

		/* The image of a lone bit with a carry in and a carry
		 * out is 0. The lowest bit of an image with a carry in
		 * is 0, and so is the next bit of the image of a lone
		 * bit. */
		if (s.low == NONE && !relay) {
			s.low = g.pos;
			if (g.carried)
				s.low += g.len > 1 ? 1 : 2;
		}
	} while (collatz_group_next(&g, n, limbs));

	s.tally[COLLATZ_TALLY_BITS] = g.pos + g.len;
	s.bits = g.pos + g.len + g.extra;
	s.ones += s.tally[COLLATZ_TALLY_ONES] - s.tally[COLLATZ_TALLY_CARRY];
	s.groups += s.tally[COLLATZ_TALLY_FREE];
	return s;
}

mp_size_t
collatz_multiply (mp_ptr    m,
                  mp_srcptr n,
                  mp_size_t limbs,
                  bool      plus)
{
	mp_limb_t const high = mpn_mul_1(m, n, limbs, 3);

	/* 3n + 1 is under 3 * 2^k for n under 2^k, so the limb above the
	 * limbs of n is at most 2 with the carry of the + 1. */
	m[limbs] = high + mpn_add_1(m, m, limbs, plus);
	return limbs + (m[limbs] != 0);
}

mp_size_t
collatz_shift (mp_ptr    n,
               mp_srcptr m,
               mp_size_t limbs,
               uint64_t  low)
{
	mp_size_t const skip = (mp_size_t)(low / GMP_NUMB_BITS);
	unsigned const shift = low % GMP_NUMB_BITS;

	limbs -= skip;
	if (!shift) {
		mpn_copyi(n, m + skip, limbs);
		return limbs;
	}
	(void)mpn_rshift(n, m + skip, limbs, shift);
	return limbs - !n[limbs - 1];
}
