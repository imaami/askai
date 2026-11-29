/** @file collatz_word.c
 *
 * The numbers of a word of Collatz sequences on limbs of libgmp, and the
 * leaves and the levels of the tree of a word (collatz_word.h). Only
 * functions of libgmp for limbs are called, which allocate no memory.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "collatz.h"
#include "collatz_word.h"

int
collatz_word_push (struct collatz_word *w,
                   uint32_t             halvings)
{
	if (!halvings || w->steps == COLLATZ_WORD_STEPS
	    || halvings > COLLATZ_WORD_BITS - 1 - w->halvings)
		return ERANGE;

	/* b = 3b + 2^A. The limbs above b are 0, so the bit A is added to
	 * them, or to limbs of b with a carry into the limb above. */
	mp_size_t const at = w->halvings / GMP_NUMB_BITS;
	mp_limb_t const bit = (mp_limb_t)1 << w->halvings % GMP_NUMB_BITS;
	mp_limb_t high = w->b_limbs ? mpn_mul_1(w->b, w->b, w->b_limbs, 3) : 0;

	if (high)
		w->b[w->b_limbs++] = high;
	if (at >= w->b_limbs) {
		w->b[at] = bit;
		w->b_limbs = at + 1;
	} else if (mpn_add_1(w->b + at, w->b + at, w->b_limbs - at, bit)) {
		w->b[w->b_limbs++] = 1;
	}
	high = mpn_mul_1(w->p, w->p, w->p_limbs, 3);
	if (high)
		w->p[w->p_limbs++] = high;
	++w->steps;
	w->halvings += halvings;
	return 0;
}

int
collatz_word_sign (struct collatz_word const *w)
{
	/* 3^K is from 2^(L-1) to 2^L - 1, where L is its length in bits,
	 * and it is 2^(L-1) only for K = 0. */
	if (w->halvings >= collatz_bits(w->p, w->p_limbs))
		return 1;
	return w->steps ? -1 : 0;
}

mp_size_t
collatz_word_gap (struct collatz_word const *w,
                  mp_ptr                     d)
{
	mp_size_t const at = w->halvings / GMP_NUMB_BITS;
	mp_limb_t const bit = (mp_limb_t)1 << w->halvings % GMP_NUMB_BITS;
	mp_size_t limbs = w->p_limbs;

	if (collatz_word_sign(w) > 0) {
		/* 2^A - 3^K: 2^A is the longer number, or as long. */
		limbs = at + 1;
		mpn_zero(d, limbs);
		d[at] = bit;
		(void)mpn_sub(d, d, limbs, w->p, w->p_limbs);
	} else {
		mpn_copyi(d, w->p, limbs);
		(void)mpn_sub_1(d + at, d + at, limbs - at, bit);
	}
	while (limbs && !d[limbs - 1])
		--limbs;
	return limbs;
}

mp_size_t
collatz_word_class (struct collatz_word const *w,
                    bool                       tail,
                    mp_ptr                     r)
{
	/* The class is modulo 2^bits. The limbs of r are a number modulo
	 * 2^(64 limbs), and the bits above the modulus are removed last. */
	uint32_t const bits = tail ? w->halvings : w->halvings + 1;
	mp_size_t limbs = (bits + GMP_NUMB_BITS - 1) / GMP_NUMB_BITS;
	mp_size_t const of_b = w->b_limbs < limbs ? w->b_limbs : limbs;

	/* r = -b, and + 2^A for the class of the word itself. b is no
	 * limbs for the empty word. */
	mpn_zero(r, limbs);
	if (of_b)
		mpn_copyi(r, w->b, of_b);
	(void)mpn_neg(r, r, limbs);
	if (!tail) {
		mp_size_t const at = w->halvings / GMP_NUMB_BITS;

		(void)mpn_add_1(r + at, r + at, limbs - at,
		                (mp_limb_t)1 << w->halvings % GMP_NUMB_BITS);
	}

	/* r = r / 3^K. For a number that 3 does not divide,
	 * mpn_divexact_by3() stores the q with 3q = r modulo 2^(64 limbs). */
	for (uint32_t i = 0; i < w->steps; ++i)
		(void)mpn_divexact_by3(r, r, limbs);
	if (bits % GMP_NUMB_BITS)
		r[limbs - 1] &= ~(mp_limb_t)0 >> (GMP_NUMB_BITS
		                                  - bits % GMP_NUMB_BITS);
	while (limbs && !r[limbs - 1])
		--limbs;
	return limbs;
}

unsigned
collatz_word_descent (struct collatz_word const *w,
                      mp_srcptr                  n,
                      mp_size_t                  limbs)
{
	mp_limb_t x[COLLATZ_WORD_LIMBS];
	mp_limb_t m[COLLATZ_WORD_LIMBS];
	mp_size_t of_x = limbs;
	uint64_t halvings = 0;
	unsigned so = 0;

	mpn_copyi(x, n, limbs);
	for (uint32_t i = 0; i < w->steps; ++i) {
		mp_size_t const of_m = collatz_multiply(m, x, of_x, true);
		uint64_t const low = mpn_scan1(m, 0);

		of_x = collatz_shift(x, m, of_m, low);
		halvings += low;
	}

	/* x is T^K(n). The number of more limbs is the greater one. */
	if (of_x > limbs)
		so |= COLLATZ_WORD_KEPT;
	if (of_x == limbs) {
		int const cmp = mpn_cmp(x, n, limbs);

		if (cmp >= 0)
			so |= COLLATZ_WORD_KEPT;
		if (!cmp)
			so |= COLLATZ_WORD_CYCLE;
	}

	/* n > b / d is n 2^A > 3^K n + b, and 3^K n + b is x with the
	 * halvings of the steps, which are A or more: x 2^(halvings - A)
	 * is compared with n. A longer number is the greater one. */
	uint64_t const more = halvings - w->halvings;
	uint64_t const bits = collatz_bits(x, of_x) + more;
	uint64_t const of_n = collatz_bits(n, limbs);

	if (bits != of_n) {
		if (bits < of_n)
			so |= COLLATZ_WORD_ABOVE;
		return so;
	}

	/* m = x 2^more is as long as n: limbs limbs. The limbs of x move up
	 * by skip limbs, and the bits that leave its highest limb are the
	 * limb above, which is a limb of m then. */
	mp_size_t const skip = (mp_size_t)(more / GMP_NUMB_BITS);
	unsigned const shift = more % GMP_NUMB_BITS;

	mpn_zero(m, limbs);
	if (shift) {
		mp_limb_t const high = mpn_lshift(m + skip, x, of_x, shift);

		if (high)
			m[skip + of_x] = high;
	} else {
		mpn_copyi(m + skip, x, of_x);
	}
	if (mpn_cmp(m, n, limbs) < 0)
		so |= COLLATZ_WORD_ABOVE;
	return so;
}

int
collatz_word_tree_init (struct collatz_word_tree *dest,
                        uint32_t const           *halvings,
                        size_t                    steps,
                        uint32_t                  repeat,
                        uint32_t                  depth)
{
	if (depth > COLLATZ_WORD_STEPS || steps > COLLATZ_WORD_STEPS
	    || steps * repeat > COLLATZ_WORD_STEPS - depth)
		return ERANGE;
	*dest = (struct collatz_word_tree){
		.root = collatz_word(),
		.most = (uint32_t)(steps * repeat) + depth,
	};
	for (uint32_t r = 0; r < repeat; ++r)
		for (size_t i = 0; i < steps; ++i) {
			if (collatz_word_push(&dest->root, halvings[i]))
				return ERANGE;
			dest->word[dest->root.steps - 1] =
				(uint16_t)halvings[i];
		}

	/* The lengths of the powers of 3 from 3^K of the first word on. */
	mp_limb_t p[COLLATZ_WORD_LIMBS];
	mp_size_t limbs = dest->root.p_limbs;

	mpn_copyi(p, dest->root.p, limbs);
	for (uint32_t k = dest->root.steps; ; ++k) {
		dest->bits[k] = (uint16_t)collatz_bits(p, limbs);
		if (k > dest->most)
			break;

		mp_limb_t const high = mpn_mul_1(p, p, limbs, 3);

		if (high)
			p[limbs++] = high;
	}
	return 0;
}

bool
collatz_word_tree_next (struct collatz_word_tree *t)
{
	/* The word of the last leaf is done with: an open word of the most
	 * steps, or a word whose tail was the leaf. The next word is the
	 * word before it with a last step of one more halving, or the tail
	 * of the word before it. */
	if (t->ended)
		return false;
	if (!t->begun) {
		t->begun = true;
		t->steps = t->root.steps;
		t->halvings = t->root.halvings;
		t->down = collatz_word_sign(&t->root) > 0;
		if (t->down) {
			t->ended = true;
			return true;
		}
	} else {
		if (t->tail) {
			/* Back to the word whose tail it was. */
			--t->steps;
			t->halvings -= t->word[t->steps];
			t->tail = false;
			t->down = false;
		}
		if (t->steps == t->root.steps) {
			t->ended = true;
			return false;
		}

		/* The word before, and the least halvings of a next step
		 * with which a word of one more step has d > 0: the
		 * halvings with which 2^A is as long as 3^K, or longer. */
		uint32_t const last = t->word[--t->steps];

		t->halvings -= last;

		uint32_t const least = t->bits[t->steps + 1] - t->halvings;

		t->word[t->steps++] = (uint16_t)(last + 1);
		t->halvings += last + 1;
		if (last + 1 == least) {
			t->tail = true;
			t->down = true;
			return true;
		}
	}

	/* An open word of fewer steps than the most: its first word below
	 * is the word with a next step of 1 halving, which is open too. */
	while (t->steps < t->most) {
		t->word[t->steps++] = 1;
		++t->halvings;
	}
	return true;
}

struct collatz_word
collatz_word_tree_word (struct collatz_word_tree const *t)
{
	struct collatz_word w = t->root;

	for (uint32_t i = t->root.steps; i < t->steps; ++i)
		(void)collatz_word_push(&w, t->word[i]);
	return w;
}

struct collatz_word_levels *
collatz_word_levels_create (struct collatz_word_tree const *tree,
                            int                            *e)
{
	/* The open words of the longest steps are under bits[most]
	 * halvings, so the rows of counts are the halvings from those of
	 * the first word to bits[most] - 1. A count is less than 2^rows,
	 * the share of a level is a number of at most bits[most] + 12
	 * bits before the 0 bits at its low end are removed, and the two
	 * limbs more are room for a caller that multiplies a share by
	 * 10^12. */
	uint32_t const top = tree->bits[tree->most];
	uint32_t const rows = top > tree->root.halvings
	                      ? top - tree->root.halvings : 1;
	uint32_t const width = top / GMP_NUMB_BITS + 3;
	struct collatz_word_levels *const l = malloc(sizeof *l);
	mp_limb_t *const counts =
		l ? calloc((size_t)rows + 4, width * sizeof *counts) : nullptr;

	*e = ENOMEM;
	if (!counts) {
		free(l);
		return nullptr;
	}
	*l = (struct collatz_word_levels){
		.tree   = tree,
		.counts = counts,
		.count  = counts + (size_t)(rows + 2) * width,
		.share  = counts + (size_t)(rows + 3) * width,
		.width  = width,
		.rows   = rows,
		.steps  = tree->root.steps,
	};

	/* The first word is the one open word of its steps, unless d > 0. */
	if (collatz_word_sign(&tree->root) <= 0)
		counts[0] = 1;
	*e = 0;
	return l;
}

void
collatz_word_levels_destroy (struct collatz_word_levels **p_levels)
{
	struct collatz_word_levels *const l = *p_levels;

	if (!l)
		return;
	free(l->counts);
	l->counts = nullptr;
	free(l);
	*p_levels = nullptr;
}

bool
collatz_word_levels_next (struct collatz_word_levels *l)
{
	struct collatz_word_tree const *const t = l->tree;

	if (l->steps >= t->most)
		return false;

	/* An open word of the level is an open word of one step fewer and
	 * a step of 1 halving or more, with fewer halvings in all than the
	 * length of 3^steps: its halvings are from low to high more than
	 * those of the first word, and the count for i halvings more is the
	 * sum of the counts of the level before for fewer than i. */
	mp_size_t const width = l->width;
	uint32_t const low = l->steps - t->root.steps;
	uint32_t const high = t->bits[++l->steps] - 1 - t->root.halvings;
	mp_limb_t *const sum = l->counts + (size_t)l->rows * width;
	mp_limb_t *const was = sum + width;

	mpn_zero(sum, width);
	mpn_zero(l->count, width);
	mpn_zero(l->share, width);
	l->exponent = 0;
	if (collatz_word_sign(&t->root) > 0)
		return true;
	for (uint32_t i = low; i <= high; ++i) {
		mp_limb_t *const row = l->counts + (size_t)i * width;

		mpn_copyi(was, row, width);
		mpn_copyi(row, sum, width);
		(void)mpn_add_n(sum, sum, was, width);

		/* The share of a word of i halvings more is 2^(high - i)
		 * parts of 2^-(halvings of the first word + high). */
		(void)mpn_add_n(l->count, l->count, row, width);
		(void)mpn_lshift(l->share, l->share, width, 1);
		(void)mpn_add_n(l->share, l->share, row, width);
	}

	/* The share as an odd number of parts. */
	mp_size_t limbs = width;

	while (limbs && !l->share[limbs - 1])
		--limbs;
	if (!limbs)
		return true;

	uint64_t const zeros = mpn_scan1(l->share, 0);
	mp_size_t const left = collatz_shift(l->share, l->share, limbs, zeros);

	mpn_zero(l->share + left, width - left);
	l->exponent = t->root.halvings + high - (uint32_t)zeros;
	return true;
}
