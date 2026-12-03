/** @file Unit tests of the groups of 1 bits of a number in
 *  src/collatz.c. The counts of a number and the four properties of the
 *  product that collatz_step() computes from the counts are compared with
 *  the number and the product themselves, read bit by bit: for every
 *  number of up to 16 bits, and for numbers of several limbs with groups
 *  and gaps across the ends of limbs. The carry into each group is
 *  compared with the carry of the addition n + 2n. The multiplication and
 *  the shift are compared with the mpz functions of libgmp. Then the sums
 *  of the sequence of 27.
 *
 *  Unit tests of the words of sequences in src/collatz_word.c: the numbers
 *  of a word, its classes and the numbers that are exceptions are compared
 *  with the same numbers computed with the mpz functions and with the
 *  steps of the sequences themselves. The leaves of a tree are compared
 *  with a recursion over the words, and their classes are a partition of
 *  the class of the first word. The levels of a tree are compared with
 *  its open leaves.
 *
 *  Unit tests of the tapes of sequences in src/collatz_tape.c: the tame
 *  and the protected starts of pseudorandom words are compared with the
 *  cap rule in mpq numbers and with a count of the steps of 1 halving,
 *  and the tame starts of sequences with the values M(n) of collatz_168. */
#include <errno.h>
#include <gmp.h>
#include <stdbit.h>
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "collatz.h"
#include "collatz_tape.h"
#include "collatz_word.h"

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

/* Stores in @p t the number K steps after the odd number @p n: T^K(n).
 * Stores the halvings of the steps in @p halvings, which is K entries.
 */
static void
steps_of (mpz_ptr     t,
          mpz_srcptr  n,
          uint32_t    k,
          uint32_t   *halvings)
{
	mpz_set(t, n);
	for (uint32_t i = 0; i < k; ++i) {
		mpz_mul_ui(t, t, 3);
		mpz_add_ui(t, t, 1);
		halvings[i] = (uint32_t)mpz_scan1(t, 0);
		mpz_fdiv_q_2exp(t, t, halvings[i]);
	}
}

/* Returns true if the @p limbs limbs at @p n are the number @p x. */
static bool
same (mp_srcptr  n,
      mp_size_t  limbs,
      mpz_srcptr x)
{
	return limbs == (mp_size_t)mpz_size(x)
	       && !mpn_cmp(n, mpz_limbs_read(x), limbs);
}

/* Checks collatz_word_descent() of @p w for the number @p n of the class
 * or of the tail of @p w, against the steps from @p n and against b and
 * @p d of the word.
 */
static void
check_descent (struct collatz_word const *w,
               mpz_srcptr                 n,
               mpz_srcptr                 b,
               mpz_srcptr                 d)
{
	uint32_t halvings[COLLATZ_WORD_STEPS];
	mpz_t t;
	mpz_t nd;

	mpz_init(t);
	mpz_init(nd);
	steps_of(t, n, w->steps, halvings);
	mpz_mul(nd, n, d);

	unsigned const want =
		(mpz_cmp(t, n) >= 0 ? COLLATZ_WORD_KEPT : 0)
		| (mpz_cmp(t, n) ? 0 : COLLATZ_WORD_CYCLE)
		| (mpz_cmp(nd, b) > 0 ? COLLATZ_WORD_ABOVE : 0);

	CHECK(collatz_word_descent(w, mpz_limbs_read(n),
	                           (mp_size_t)mpz_size(n)) == want);

	/* A number over b / d of the class comes down, and with the
	 * halvings of the word itself a smaller one does not. */
	CHECK((want & COLLATZ_WORD_ABOVE) ? !(want & COLLATZ_WORD_KEPT) : true);
	mpz_clear(nd);
	mpz_clear(t);
}

/* Checks the word of the @p steps halvings at @p halvings: its numbers,
 * the class of the word and the class of its tail, and for a word with
 * d > 0 the first @p more + 1 numbers of each class as exceptions.
 */
static void
check_word (uint32_t const *halvings,
            uint32_t        steps,
            unsigned        more)
{
	struct collatz_word w = collatz_word();
	uint32_t got[COLLATZ_WORD_STEPS];
	mp_limb_t limbs[COLLATZ_WORD_LIMBS];
	uint32_t total = 0;
	mpz_t b;
	mpz_t p;
	mpz_t d;
	mpz_t r;
	mpz_t mod;
	mpz_t t;

	mpz_init(b);
	mpz_init_set_ui(p, 1);
	mpz_init(d);
	mpz_init(r);
	mpz_init(mod);
	mpz_init(t);
	CHECK(same(w.p, w.p_limbs, p) && !w.b_limbs && !collatz_word_sign(&w));
	for (uint32_t i = 0; i < steps; ++i) {
		CHECK(!collatz_word_push(&w, halvings[i]));
		mpz_set_ui(t, 0);
		mpz_setbit(t, total);
		mpz_addmul_ui(t, b, 3);
		mpz_set(b, t);
		mpz_mul_ui(p, p, 3);
		total += halvings[i];
	}
	CHECK(w.steps == steps && w.halvings == total);
	CHECK(same(w.b, w.b_limbs, b) && same(w.p, w.p_limbs, p));

	/* d = 2^A - 3^K. */
	mpz_setbit(d, total);
	mpz_sub(d, d, p);
	CHECK(collatz_word_sign(&w) == mpz_sgn(d));
	mpz_abs(t, d);
	CHECK(same(limbs, collatz_word_gap(&w, limbs), t));

	/* The class of the word, and then of its tail: r = (top - b) / 3^K
	 * modulo 2^bits, where top is 2^A for the word and 0 for the tail. */
	for (unsigned tail = 0; tail < 2 && tail <= steps; ++tail) {
		uint32_t const bits = total + 1 - tail;

		mpz_set_ui(mod, 0);
		mpz_setbit(mod, bits);
		CHECK(mpz_invert(t, p, mod));
		mpz_set_ui(r, 0);
		if (!tail)
			mpz_setbit(r, total);
		mpz_sub(r, r, b);
		mpz_mul(r, r, t);
		mpz_mod(r, r, mod);
		CHECK(same(limbs, collatz_word_class(&w, tail, limbs), r));

		/* The sequence of each number of the class starts with the
		 * word: with halvings of the last step that are not less,
		 * for the tail. 2^A T^K(n) = 3^K n + b for the word. */
		for (unsigned j = 0; j <= more; ++j) {
			steps_of(t, r, steps, got);
			if (steps) {
				uint32_t const last = halvings[steps - 1];

				CHECK(!memcmp(got, halvings,
				              (steps - 1) * sizeof *got));
				CHECK(tail ? got[steps - 1] >= last
				           : got[steps - 1] == last);
			}
			if (!tail) {
				mpz_mul_2exp(t, t, total);
				mpz_submul(t, p, r);
				CHECK(!mpz_cmp(t, b));
			}
			if (mpz_sgn(d) > 0)
				check_descent(&w, r, b, d);
			mpz_add(r, r, mod);
		}
	}
	mpz_clear(t);
	mpz_clear(mod);
	mpz_clear(r);
	mpz_clear(d);
	mpz_clear(p);
	mpz_clear(b);
}

/* Every word of up to 6 steps with up to 4 halvings a step, random words,
 * and the longest words.
 */
static void
check_words (void)
{
	uint32_t halvings[COLLATZ_WORD_STEPS];
	struct collatz_word w = collatz_word();

	check_word(nullptr, 0, 3);
	for (uint32_t steps = 1; steps <= 6; ++steps)
		for (uint32_t code = 0; code < 1U << 2 * steps; ++code) {
			for (uint32_t i = 0; i < steps; ++i)
				halvings[i] = 1 + (code >> 2 * i & 3U);
			check_word(halvings, steps, 3);
		}
	for (unsigned round = 0; round < 2000; ++round) {
		uint32_t const steps = 1 + (uint32_t)(random64() % 60);

		for (uint32_t i = 0; i < steps; ++i)
			halvings[i] = 1 + (uint32_t)(random64() % 4)
			              * (uint32_t)(random64() % 3);
		check_word(halvings, steps, 1);
	}

	/* The words of the most steps and of the most halvings. The second
	 * is the word with d > 0 whose b is the longest. */
	for (uint32_t i = 0; i < COLLATZ_WORD_STEPS; ++i)
		halvings[i] = 1;
	check_word(halvings, COLLATZ_WORD_STEPS, 0);
	halvings[COLLATZ_WORD_STEPS - 1] =
		COLLATZ_WORD_BITS - COLLATZ_WORD_STEPS;
	check_word(halvings, COLLATZ_WORD_STEPS, 0);
	halvings[0] = COLLATZ_WORD_BITS - 1;
	check_word(halvings, 1, 0);
	halvings[0] = 1;

	/* Numbers of the tail of the word of one step of 2 halvings whose
	 * step is many more halvings: n = (5 2^h - 1) / 3 for an odd h, and
	 * T(n) = 5. For this word b = 1 and d = 1. T(n) with the halvings
	 * over 2 is as long as n, and for h = 65 and h = 129 it is one limb
	 * more than T(n). */
	mpz_t n;
	mpz_t one;

	mpz_init(n);
	mpz_init_set_ui(one, 1);
	w = collatz_word();
	CHECK(!collatz_word_push(&w, 2));
	for (unsigned h = 3; h < 200; h += 2) {
		mpz_set_ui(n, 5);
		mpz_mul_2exp(n, n, h);
		mpz_sub_ui(n, n, 1);
		mpz_divexact_ui(n, n, 3);
		check_descent(&w, n, one, one);
		CHECK(collatz_word_descent(&w, mpz_limbs_read(n),
		                           (mp_size_t)mpz_size(n))
		      == COLLATZ_WORD_ABOVE);
	}
	mpz_clear(one);
	mpz_clear(n);
	w = collatz_word();

	/* A step of 0 halvings, a step over the most steps, and halvings
	 * over the most halvings are refused, and the word is unchanged. */
	CHECK(collatz_word_push(&w, 0) == ERANGE && !w.steps);
	CHECK(!collatz_word_push(&w, COLLATZ_WORD_BITS - 2));
	CHECK(collatz_word_push(&w, 2) == ERANGE);
	CHECK(!collatz_word_push(&w, 1) && collatz_word_push(&w, 1) == ERANGE);
	CHECK(w.steps == 2 && w.halvings == COLLATZ_WORD_BITS - 1);
	w = collatz_word();
	for (uint32_t i = 0; i < COLLATZ_WORD_STEPS; ++i)
		CHECK(!collatz_word_push(&w, 1));
	CHECK(collatz_word_push(&w, 1) == ERANGE
	      && w.steps == COLLATZ_WORD_STEPS);
}

/* The leaves below the word of the @p steps halvings at @p word, with
 * words of up to @p left steps more, by the definition of a tree: each is
 * compared with the next leaf of @p t. Adds the share of the class of each
 * leaf to @p share, as 2^(COLLATZ_WORD_BITS - bits) for a class modulo
 * 2^bits, and 1 to @p *open for each open leaf.
 */
static void
check_leaves (struct collatz_word_tree *t,
              uint32_t                 *word,
              uint32_t                  steps,
              uint32_t                  left,
              mpz_ptr                   share,
              uint64_t                 *open)
{
	uint32_t halvings = 0;
	mpz_t p;
	mpz_t two;

	mpz_init(p);
	mpz_init(two);
	for (uint32_t i = 0; i < steps; ++i)
		halvings += word[i];
	mpz_ui_pow_ui(p, 3, steps);
	mpz_setbit(two, halvings);

	bool const down = mpz_cmp(two, p) > 0;
	bool tail = false;

	if (!down && left) {
		/* The words with one more step, the open ones first. */
		mpz_mul_ui(p, p, 3);
		for (word[steps] = 1; ; ++word[steps]) {
			mpz_mul_2exp(two, two, 1);
			if (mpz_cmp(two, p) > 0)
				break;
			check_leaves(t, word, steps + 1, left - 1, share, open);
		}
		halvings += word[steps++];
		tail = true;
	}

	/* The leaf: the word itself, or the tail of the word. */
	CHECK(collatz_word_tree_next(t));
	CHECK(t->steps == steps && t->halvings == halvings);
	CHECK(t->down == (down || tail) && t->tail == tail);
	for (uint32_t i = 0; i < steps; ++i)
		CHECK(t->word[i] == word[i]);

	struct collatz_word const w = collatz_word_tree_word(t);

	CHECK(w.steps == steps && w.halvings == halvings);
	CHECK((collatz_word_sign(&w) > 0) == (down || tail));
	mpz_set_ui(two, 0);
	mpz_setbit(two, COLLATZ_WORD_BITS - (tail ? halvings : halvings + 1));
	mpz_add(share, share, two);
	if (!down && !tail)
		++*open;
	mpz_clear(two);
	mpz_clear(p);
}

/* Checks the tree of a word with @p depth steps more: the word is the
 * @p steps halvings at @p halvings, written @p repeat times in a row.
 * Returns the number of its open leaves.
 */
static uint64_t
check_tree (uint32_t const *halvings,
            uint32_t        steps,
            uint32_t        repeat,
            uint32_t        depth)
{
	static struct collatz_word_tree t;
	uint32_t word[COLLATZ_WORD_STEPS];
	uint32_t total = 0;
	uint64_t open = 0;
	mpz_t share;
	mpz_t whole;

	mpz_init(share);
	mpz_init(whole);
	CHECK(!collatz_word_tree_init(&t, halvings, steps, repeat, depth));
	for (uint32_t i = 0; i < steps * repeat; ++i) {
		word[i] = halvings[i % steps];
		total += word[i];
	}
	check_leaves(&t, word, steps * repeat, depth, share, &open);
	CHECK(!collatz_word_tree_next(&t) && !collatz_word_tree_next(&t));

	/* The classes of the leaves are a partition of the class of the
	 * first word, which is a class modulo 2^(A+1). */
	mpz_setbit(whole, COLLATZ_WORD_BITS - (total + 1));
	CHECK(!mpz_cmp(share, whole));
	mpz_clear(whole);
	mpz_clear(share);
	return open;
}

/* Trees of the empty word, whose open leaves are 1, 2, 3, 7, 12, 30, 85,
 * 173 and 476 for 1 to 9 steps, and trees of other words.
 */
static void
check_trees (void)
{
	static uint64_t const open[] = { 1, 1, 2, 3, 7, 12, 30, 85, 173, 476 };
	static uint32_t const up[] = { 1, 1, 2 };
	static uint32_t const down[] = { 1, 3 };
	static struct collatz_word_tree t;
	uint32_t halvings[COLLATZ_WORD_STEPS];

	for (uint32_t depth = 0; depth < 10; ++depth)
		CHECK(check_tree(nullptr, 0, 1, depth) == open[depth]);
	for (uint32_t depth = 0; depth < 6; ++depth) {
		(void)check_tree(up, 3, 1, depth);
		(void)check_tree(up, 3, 4, depth);

		/* A word with d > 0 is the one leaf of its tree. */
		CHECK(!check_tree(down, 2, 1, depth));
	}

	/* A long first word, and the deepest tree: its first leaves are the
	 * open words of COLLATZ_WORD_STEPS steps of 1 halving, and of 2
	 * halvings in the last step. */
	for (uint32_t i = 0; i < 1200; ++i)
		halvings[i] = 1 + i % 2;
	(void)check_tree(halvings, 1200, 1, 3);
	CHECK(!collatz_word_tree_init(&t, nullptr, 0, 1, COLLATZ_WORD_STEPS));
	CHECK(collatz_word_tree_next(&t) && !t.down
	      && t.steps == COLLATZ_WORD_STEPS
	      && t.halvings == COLLATZ_WORD_STEPS);
	CHECK(collatz_word_tree_next(&t) && !t.down
	      && t.steps == COLLATZ_WORD_STEPS
	      && t.halvings == COLLATZ_WORD_STEPS + 1
	      && t.word[COLLATZ_WORD_STEPS - 1] == 2);

	/* Words that are too long with the depth, and a step of 0
	 * halvings. */
	CHECK(collatz_word_tree_init(&t, up, 3, 1, COLLATZ_WORD_STEPS - 2)
	      == ERANGE);
	CHECK(collatz_word_tree_init(&t, up, 3, 683, 0) == ERANGE);
	CHECK(!collatz_word_tree_init(&t, up, 3, 682, 2));
	halvings[5] = 0;
	CHECK(collatz_word_tree_init(&t, halvings, 6, 1, 0) == ERANGE);
	halvings[5] = COLLATZ_WORD_BITS;
	CHECK(collatz_word_tree_init(&t, halvings, 6, 1, 0) == ERANGE);
}

/* Checks the levels of the tree of the word of the @p steps halvings at
 * @p halvings with @p depth steps more: the count and the share of each
 * level against the open leaves of the tree of as many steps.
 */
static void
check_levels (uint32_t const *halvings,
              uint32_t        steps,
              uint32_t        depth)
{
	static struct collatz_word_tree whole;
	static struct collatz_word_tree part;
	struct collatz_word_levels *l;
	int e = -1;
	mpz_t count;
	mpz_t share;
	mpz_t got;

	mpz_init(count);
	mpz_init(share);
	mpz_init(got);
	CHECK(!collatz_word_tree_init(&whole, halvings, steps, 1, depth));
	l = collatz_word_levels_create(&whole, &e);
	CHECK(l && !e);
	for (uint32_t k = 1; l && k <= depth; ++k) {
		/* The open leaves of the tree with k steps more are the
		 * words of the level: their number, and the sum of their
		 * shares 2^-A as parts of 2^-COLLATZ_WORD_BITS. */
		mpz_set_ui(count, 0);
		mpz_set_ui(share, 0);
		CHECK(!collatz_word_tree_init(&part, halvings, steps, 1, k));
		while (collatz_word_tree_next(&part)) {
			if (part.down)
				continue;
			mpz_add_ui(count, count, 1);
			mpz_set_ui(got, 0);
			mpz_setbit(got, COLLATZ_WORD_BITS - part.halvings);
			mpz_add(share, share, got);
		}
		CHECK(collatz_word_levels_next(l) && l->steps == steps + k);
		mpz_import(got, l->width, -1, sizeof *l->count, 0, 0, l->count);
		CHECK(!mpz_cmp(got, count));
		mpz_import(got, l->width, -1, sizeof *l->share, 0, 0, l->share);
		CHECK(mpz_sgn(got) ? mpz_odd_p(got) : !l->exponent);
		mpz_mul_2exp(got, got, COLLATZ_WORD_BITS - l->exponent);
		CHECK(!mpz_cmp(got, share));
	}
	CHECK(!l || !collatz_word_levels_next(l));
	collatz_word_levels_destroy(&l);
	CHECK(!l);
	collatz_word_levels_destroy(&l);
	mpz_clear(got);
	mpz_clear(share);
	mpz_clear(count);
}

/* The levels of the tree of the empty word and of other words. The words
 * of 40 steps whose sequence did not come down are 6113392816333320, and
 * the levels of the deepest tree are computed to the last one.
 */
static void
check_all_levels (void)
{
	static uint32_t const up[] = { 1, 1, 2 };
	static uint32_t const down[] = { 1, 3 };
	static uint32_t const mixed[] = { 3, 1, 1, 1, 1, 1 };
	static struct collatz_word_tree t;
	struct collatz_word_levels *l;
	int e = -1;

	check_levels(nullptr, 0, 12);
	check_levels(up, 3, 9);
	check_levels(down, 2, 5);
	check_levels(mixed, 6, 8);
	CHECK(!collatz_word_tree_init(&t, nullptr, 0, 1, 40));
	l = collatz_word_levels_create(&t, &e);
	CHECK(l && !e);
	for (uint32_t k = 1; l && k <= 40; ++k)
		CHECK(collatz_word_levels_next(l));
	CHECK(l && l->count[0] == UINT64_C(6113392816333320) && !l->count[1]);
	collatz_word_levels_destroy(&l);
	CHECK(!collatz_word_tree_init(&t, nullptr, 0, 1, COLLATZ_WORD_STEPS));
	l = collatz_word_levels_create(&t, &e);
	CHECK(l && !e);
	for (uint32_t k = 1; l && k <= COLLATZ_WORD_STEPS; ++k)
		CHECK(collatz_word_levels_next(l));
	CHECK(l && !collatz_word_levels_next(l) && (l->share[0] & 1));
	collatz_word_levels_destroy(&l);
}

/* A tape of the tests: the cap rule in mpq numbers, and the place of the
 * last step of 2 halvings.
 */
struct model {
	mpq_t    c;        /* the cap while the start is tame */
	uint64_t steps;
	uint64_t tame;     /* the first steps that are tame */
	uint64_t spaced;   /* the first steps that are protected */
	uint64_t two;      /* 1 + the step of the last step of 2, or 0 */
	uint32_t spacing;
};

/* Reads a step of @p v halvings into @p m. */
static void
model_push (struct model *m,
            uint64_t      v)
{
	mpz_ptr const num = mpq_numref(m->c);
	mpz_ptr const den = mpq_denref(m->c);

	if (m->tame == m->steps && v == 1) {
		mpz_mul_ui(num, num, 3);
		mpz_mul_2exp(den, den, 1);
		mpq_canonicalize(m->c);
		if (mpq_cmp_ui(m->c, 1, 1) > 0)
			mpq_set_ui(m->c, 1, 1);
		++m->tame;
	} else if (m->tame == m->steps && v == 2
	           && mpq_cmp_ui(m->c, 2, 3) > 0) {
		mpz_mul_ui(num, num, 3);
		mpz_submul_ui(num, den, 2);
		mpz_mul_2exp(den, den, 2);
		mpq_canonicalize(m->c);
		++m->tame;
	}
	if (m->spaced == m->steps
	    && (v == 1
	        || (v == 2 && (!m->two || m->steps - m->two >= m->spacing))))
		++m->spaced;
	if (v == 2)
		m->two = m->steps + 1;
	++m->steps;
}

/* Compares the tape @p t with the model @p m: the counts, and the cap
 * N / 2^h with the cap of @p m while the start is tame.
 */
static void
check_model (struct collatz_tape const *t,
             struct model const        *m)
{
	CHECK(t->steps == m->steps && t->tame == m->tame
	      && t->spaced == m->spaced);
	if (t->tame != t->steps)
		return;

	mpq_t got;

	mpq_init(got);
	mpz_import(mpq_numref(got), (size_t)t->limbs, -1, sizeof *t->cap, 0, 0,
	           t->cap);
	mpz_mul_2exp(mpq_denref(got), mpq_denref(got), t->h);
	CHECK(t->limbs >= 1 && t->cap[t->limbs - 1] && (t->cap[0] & 1));
	CHECK(mpq_equal(got, m->c));
	mpq_clear(got);
}

/* The tame and the protected starts of three kinds of pseudorandom words,
 * with the spacings 1 to 5: steps of 1 to 4 halvings; long tame words,
 * whose steps of 2 halvings come where the cap allows them; and the word
 * with a step of 2 halvings wherever the cap allows it, whose cap is
 * thousands of bits long.
 */
static void
check_tape_words (void)
{
	static struct collatz_tape t;
	struct model m = {};

	CHECK(!collatz_tape_init(&t, 1));
	mpq_init(m.c);
	for (unsigned word = 0; word < 3000; ++word) {
		unsigned const kind = word < 2000 ? 0 : word < 2990 ? 1 : 2;
		uint64_t const len = kind == 2 ? 3000
		                               : 1 + random64() % (kind ? 2000 : 300);
		mp_size_t most = 1;

		t.spacing = 1 + word % 5;
		collatz_tape_rewind(&t);
		mpq_set_ui(m.c, 1, 1);
		m.steps = 0;
		m.tame = 0;
		m.spaced = 0;
		m.two = 0;
		m.spacing = t.spacing;
		for (uint64_t i = 0; i < len; ++i) {
			uint64_t const r = random64() % 100;
			bool const over = mpq_cmp_ui(m.c, 2, 3) > 0;
			uint64_t v = r < 70 ? 1 : r < 95 ? 2 : r < 98 ? 3 : 4;

			if (kind)
				v = over && (kind == 2 || r < 50) ? 2
				    : kind == 1 && r == 99 ? 3 : 1;
			CHECK(!collatz_tape_push(&t, v));
			model_push(&m, v);
			check_model(&t, &m);
			if (t.limbs > most)
				most = t.limbs;
		}
		for (mp_size_t i = t.limbs; i <= most; ++i)
			CHECK(!t.cap[i]);
		collatz_tape_rewind(&t);
		CHECK(!t.steps && !t.tame && !t.spaced && !t.h && t.limbs == 1
		      && t.cap[0] == 1 && t.ones == t.spacing);
		for (mp_size_t i = 1; i <= most; ++i)
			CHECK(!t.cap[i]);
	}
	mpq_clear(m.c);
	collatz_tape_fini(&t);
	CHECK(!t.cap && !t.room);
	collatz_tape_fini(nullptr);
}

/* Returns the steps of the tame start of the sequence of the odd number
 * @p n, which is M(n) of collatz_168, read into @p t.
 */
static uint64_t
tame_steps (struct collatz_tape *t,
            uint64_t             n)
{
	mpz_t x;

	mpz_init(x);
	mpz_import(x, 1, -1, sizeof n, 0, 0, &n);
	collatz_tape_rewind(t);
	while (t->tame == t->steps && mpz_cmp_ui(x, 1)) {
		mpz_mul_ui(x, x, 3);
		mpz_add_ui(x, x, 1);

		uint64_t const v = mpz_scan1(x, 0);

		mpz_tdiv_q_2exp(x, x, v);
		CHECK(!collatz_tape_push(t, v));
	}
	mpz_clear(x);
	return t->tame;
}

/* The values of M(n) that collatz_168 lists, and the largest value for the
 * odd numbers under 400000, 23 first at 256681. Then the limits of the
 * arguments and of the cap.
 */
static void
check_tape_sequences (void)
{
	static struct collatz_tape t;
	static struct collatz_tape copy;
	uint64_t most = 0;
	uint64_t at = 0;

	CHECK(!collatz_tape_init(&t, 1));
	CHECK(tame_steps(&t, 31328169) == 37);
	CHECK(tame_steps(&t, 3708151977) == 47);
	CHECK(tame_steps(&t, UINT64_C(737914100713)) == 56);
	CHECK(tame_steps(&t, UINT64_C(3254686900905)) == 53);
	for (uint64_t n = 1; n < 400000; n += 2) {
		uint64_t const steps = tame_steps(&t, n);

		if (steps > most) {
			most = steps;
			at = n;
		}
	}
	CHECK(most == 23 && at == 256681);

	CHECK(collatz_tape_init(nullptr, 1) == EINVAL);
	copy = t;
	CHECK(collatz_tape_init(&t, 0) == EINVAL && !memcmp(&t, &copy, sizeof t));
	collatz_tape_fini(&t);
	CHECK(!collatz_tape_init(&t, 2));
	t.h = COLLATZ_TAPE_BITS - 1;
	copy = t;
	CHECK(collatz_tape_push(&t, 1) == ERANGE && !memcmp(&t, &copy, sizeof t));
	CHECK(!collatz_tape_push(&t, 3) && t.steps == 1 && !t.tame && !t.spaced);
	collatz_tape_fini(&t);
}

int
main (void)
{
	check_small();
	check_wide();
	check_sequence();
	check_words();
	check_trees();
	check_all_levels();
	check_tape_words();
	check_tape_sequences();
	return check_report("collatz");
}
