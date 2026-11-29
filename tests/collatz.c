/** @file Unit tests of the groups of 1 bits of a number in
 *  src/collatz.c. The counts of a number and the four properties of the
 *  product that collatz_step() computes from the counts are compared with
 *  the number and the product themselves, read bit by bit: for every
 *  number of up to 16 bits, and for numbers of several limbs with groups
 *  and gaps across the ends of limbs. The carry into each group is
 *  compared with the carry of the addition n + 2n. The multiplication and
 *  the shift are compared with the mpz functions of libgmp. Last, the
 *  sums of the sequence of 27. */
#include <gmp.h>
#include <stdbit.h>
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "collatz.h"

enum {
	LIMBS = 9,  /* limbs of the largest number of the tests */
};

/* The counts of a number that the tests read bit by bit. */
struct counts {
	uint64_t bits;
	uint64_t ones;
	uint64_t groups;
	uint64_t lone;
	uint64_t low;  /* position of the lowest 1 bit */
};

/* Returns the counts of the positive number @p x. */
static struct counts
count (mpz_srcptr x)
{
	struct counts c = {
		.bits = mpz_sizeinbase(x, 2),
		.ones = mpz_popcount(x),
		.low  = mpz_scan1(x, 0),
	};

	for (uint64_t i = 0; i < c.bits; ++i) {
		bool const below = i && mpz_tstbit(x, i - 1);
		bool const above = mpz_tstbit(x, i + 1);

		if (!mpz_tstbit(x, i) || below)
			continue;
		++c.groups;
		c.lone += !above;
	}
	return c;
}

/* Checks collatz_step() and the groups of the @p limbs limbs at @p n
 * against the number and the product 3n + @p plus themselves. Returns the
 * step.
 */
static struct collatz_step
check_step (mp_srcptr n,
            mp_size_t limbs,
            bool      plus)
{
	struct collatz_step const s = collatz_step(n, limbs, plus);
	mpz_t x;
	mpz_t m;
	mpz_t carries;

	mpz_init(x);
	mpz_init(m);
	mpz_init(carries);
	mpz_import(x, (size_t)limbs, -1, sizeof *n, 0, 0, n);
	mpz_mul_ui(m, x, 3);
	mpz_add_ui(m, m, plus);

	struct counts const of_n = count(x);
	struct counts const of_m = count(m);

	CHECK(collatz_bits(n, limbs) == of_n.bits);
	CHECK(s.tally[COLLATZ_TALLY_BITS] == of_n.bits);
	CHECK(s.tally[COLLATZ_TALLY_ONES] == of_n.ones);
	CHECK(s.tally[COLLATZ_TALLY_GROUPS] == of_n.groups);
	CHECK(s.tally[COLLATZ_TALLY_LONE] == of_n.lone);
	CHECK(s.tally[COLLATZ_TALLY_FREE] + s.tally[COLLATZ_TALLY_TOUCH]
	      + s.tally[COLLATZ_TALLY_CARRY] + 1 == of_n.groups);
	CHECK(s.tally[COLLATZ_TALLY_EXTRA] == of_m.bits - of_n.bits);
	CHECK(s.bits == of_m.bits);
	CHECK(s.ones == of_m.ones);
	CHECK(s.groups == of_m.groups);
	CHECK(s.low == of_m.low);

	/* Bit i of m is the sum of the bits i of n and of 2n and of the
	 * carry into bit i, so the three numbers together are the
	 * carries. The + 1 is a carry into bit 0. */
	mpz_mul_2exp(carries, x, 1);
	mpz_xor(carries, carries, x);
	mpz_xor(carries, carries, m);

	struct collatz_group g = collatz_group(n, limbs, plus);
	uint64_t groups = 0;
	uint64_t relays = 0;
	uint64_t lone0 = 0;
	uint64_t middle = 0;
	uint64_t top = 0;

	do {
		bool const carried = mpz_tstbit(carries, g.pos);

		CHECK(mpz_tstbit(x, g.pos) && g.len);
		CHECK(!g.pos || !mpz_tstbit(x, g.pos - 1));
		CHECK(mpz_scan0(x, g.pos) == g.pos + g.len);
		CHECK(g.carried == carried);
		CHECK(g.extra == 1U + (g.len > 1 || carried));
		CHECK(g.gap
		      ? mpz_scan1(x, g.pos + g.len) == g.pos + g.len + g.gap
		      : g.event == COLLATZ_FREE);
		CHECK(!g.gap
		      || g.event == (g.gap > g.extra ? COLLATZ_FREE :
		                     g.gap < g.extra ? COLLATZ_CARRY
		                                     : COLLATZ_TOUCH));
		++groups;
		relays += g.len == 1 && g.event == COLLATZ_CARRY;

		/* The image of a lone bit that no carry enters is 11. The
		 * image of every other group is 1 0, a run of 1 bits that
		 * is as long as the group without 2 bits or without 1 bit
		 * if a carry enters, and then 0 1 or 0. */
		lone0 += g.len == 1 && !carried;
		middle += g.len + carried > 2;
		top = g.pos + g.len;
	} while (collatz_group_next(&g, n, limbs));

	CHECK(groups == of_n.groups);
	CHECK(relays == s.tally[COLLATZ_TALLY_RELAY]);
	CHECK(lone0 == s.tally[COLLATZ_TALLY_LONE0]);
	CHECK(middle == s.tally[COLLATZ_TALLY_MIDDLE]);

	/* The counts of the product are sums of the counts of the number
	 * (struct collatz_step). */
	CHECK(of_m.ones + s.tally[COLLATZ_TALLY_CARRY] == of_n.ones + lone0);
	CHECK(of_m.groups + lone0 + s.tally[COLLATZ_TALLY_CARRY]
	      == of_n.groups + middle + s.tally[COLLATZ_TALLY_FREE] + !plus);
	CHECK(top == of_n.bits);
	CHECK(!g.gap && !collatz_group_next(&g, n, limbs));

	mpz_clear(carries);
	mpz_clear(m);
	mpz_clear(x);
	return s;
}

/* Checks collatz_multiply() and collatz_shift() for the @p limbs limbs at
 * @p n against the mpz functions, and the step of the result against the
 * step of @p n.
 */
static void
check_product (mp_srcptr n,
               mp_size_t limbs,
               bool      plus)
{
	struct collatz_step const s = check_step(n, limbs, plus);
	mp_limb_t m[LIMBS + 1];
	mp_limb_t odd[LIMBS + 1];
	mpz_t x;

	mpz_init(x);
	mpz_import(x, (size_t)limbs, -1, sizeof *n, 0, 0, n);
	mpz_mul_ui(x, x, 3);
	mpz_add_ui(x, x, plus);

	mp_size_t const m_limbs = collatz_multiply(m, n, limbs, plus);

	CHECK(m_limbs == (mp_size_t)mpz_size(x));
	CHECK(!mpn_cmp(m, mpz_limbs_read(x), m_limbs));

	uint64_t const low = mpz_scan1(x, 0);
	mp_size_t const odd_limbs = collatz_shift(odd, m, m_limbs, low);

	mpz_fdiv_q_2exp(x, x, low);
	CHECK(odd_limbs == (mp_size_t)mpz_size(x));
	CHECK(!mpn_cmp(odd, mpz_limbs_read(x), odd_limbs));

	/* The same in place. */
	CHECK(collatz_shift(m, m, m_limbs, low) == odd_limbs);
	CHECK(!mpn_cmp(m, odd, odd_limbs));

	/* The result is odd, so its step can be the next of a sequence. */
	struct collatz_step const next = check_step(odd, odd_limbs, plus);

	CHECK(odd[0] & 1);
	CHECK(collatz_step_agrees(&s, &next, low));
	mpz_clear(x);
}

static uint64_t random_state = UINT64_C(88172645463325252);

/* Returns the next number of a xorshift generator. */
static uint64_t
random64 (void)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 7;
	random_state ^= random_state << 17;
	return random_state;
}

/* Every number of up to 16 bits: 3n for each, and 3n + 1 for each odd
 * one.
 */
static void
check_small (void)
{
	for (mp_limb_t n = 1; n < 1U << 16U; ++n) {
		check_product(&n, 1, false);
		if (n & 1)
			check_product(&n, 1, true);
	}
}

/* Returns a limb for check_wide(): two of three are random bits. The
 * others are all 0 bits, all 1 bits, or 1 bits from a random bit up or
 * down.
 */
static mp_limb_t
shape (void)
{
	mp_limb_t const ones = ~(mp_limb_t)0;
	uint64_t const r = random64();
	unsigned const at = (r >> 8) % GMP_NUMB_BITS;

	if (r % 3)
		return (mp_limb_t)random64();
	switch (r >> 4 & 3) {
	case 0:  return 0;
	case 1:  return ones;
	case 2:  return ones << at;
	default: return ones >> at;
	}
}

/* Numbers of 1 to LIMBS limbs: random limbs, limbs of long runs, and the
 * shapes whose groups and gaps end at the ends of limbs.
 */
static void
check_wide (void)
{
	mp_limb_t const ones = ~(mp_limb_t)0;
	mp_limb_t const odds = ones / 3;  /* 0101...01 */
	mp_limb_t n[LIMBS];

	for (mp_size_t limbs = 1; limbs <= LIMBS; ++limbs) {
		for (unsigned round = 0; round < 200; ++round) {
			for (mp_size_t i = 0; i < limbs; ++i)
				n[i] = shape();
			n[0] |= 1;
			n[limbs - 1] |= (mp_limb_t)1
			                << (random64() % GMP_NUMB_BITS);
			check_product(n, limbs, false);
			check_product(n, limbs, true);
		}

		/* All 1 bits, alternating bits, and a number whose groups
		 * are whole limbs. */
		for (mp_size_t i = 0; i < limbs; ++i)
			n[i] = ones;
		check_product(n, limbs, false);
		check_product(n, limbs, true);
		for (mp_size_t i = 0; i < limbs; ++i)
			n[i] = odds;
		check_product(n, limbs, false);
		check_product(n, limbs, true);
		for (mp_size_t i = 0; i < limbs; ++i)
			n[i] = i & 1 ? 0 : ones;
		n[limbs - 1] |= (mp_limb_t)1 << (GMP_NUMB_BITS - 1);
		check_product(n, limbs, false);
		check_product(n, limbs, true);

		/* The lowest bit and the highest bit alone. */
		memset(n, 0, sizeof n);
		n[0] = 1;
		n[limbs - 1] |= (mp_limb_t)1 << (GMP_NUMB_BITS - 1);
		check_product(n, limbs, false);
		check_product(n, limbs, true);
	}
}

/* The sequence of 27: 41 multiplications and 70 halvings to the number 1,
 * and the sums of the counts of its numbers.
 */
static void
check_sequence (void)
{
	static uint64_t const sums[COLLATZ_TALLIES] = {
		[COLLATZ_TALLY_BITS]   = 338,
		[COLLATZ_TALLY_ONES]   = 204,
		[COLLATZ_TALLY_GROUPS] = 113,
		[COLLATZ_TALLY_LONE]   = 64,
		[COLLATZ_TALLY_FREE]   = 18,
		[COLLATZ_TALLY_TOUCH]  = 22,
		[COLLATZ_TALLY_CARRY]  = 32,
		[COLLATZ_TALLY_RELAY]  = 13,
		[COLLATZ_TALLY_LONE0]  = 29,
		[COLLATZ_TALLY_MIDDLE] = 42,
		[COLLATZ_TALLY_EXTRA]  = 66,
	};
	uint64_t total[COLLATZ_TALLIES] = {};
	uint64_t halvings = 0;
	uint64_t steps = 0;
	mp_limb_t n[2] = { 27 };
	mp_limb_t m[2];
	mp_size_t limbs = 1;
	struct collatz_step s = collatz_step(n, limbs, true);

	while (limbs != 1 || n[0] != 1) {
		mp_size_t const m_limbs = collatz_multiply(m, n, limbs, true);
		uint64_t const low = mpn_scan1(m, 0);

		limbs = collatz_shift(n, m, m_limbs, low);
		for (unsigned i = 0; i < COLLATZ_TALLIES; ++i)
			total[i] += s.tally[i];
		halvings += low;
		++steps;

		struct collatz_step const next = collatz_step(n, limbs, true);

		CHECK(collatz_step_agrees(&s, &next, low));
		s = next;
	}
	CHECK(steps == 41 && halvings == 70);
	CHECK(!memcmp(total, sums, sizeof total));

	/* The sequence is from a number of 5 bits to a number of 1 bit. */
	CHECK(5 + total[COLLATZ_TALLY_EXTRA] - halvings == 1);
}

int
main (void)
{
	check_small();
	check_wide();
	check_sequence();
	return check_report("collatz");
}
