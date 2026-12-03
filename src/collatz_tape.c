/** @file collatz_tape.c
 *
 * The tame and the protected starts of the tape of a Collatz sequence,
 * read one step at a time (collatz_tape.h).
 */
#include <errno.h>
#include <stdlib.h>

#include "collatz_tape.h"

/* Makes room for @p limbs limbs of N in @p t: the room doubles, or grows
 * to @p limbs if that is more. The limbs that the room gains are 0.
 * Returns 0, or ENOMEM and leaves @p t unchanged.
 */
static int
collatz_tape_room (struct collatz_tape *t,
                   mp_size_t            limbs)
{
	if (limbs <= t->room)
		return 0;

	mp_size_t const room = limbs > 2 * t->room ? limbs : 2 * t->room;
	mp_limb_t *const cap = realloc(t->cap, (size_t)room * sizeof *cap);

	if (!cap)
		return ENOMEM;
	mpn_zero(cap + t->room, room - t->room);
	t->cap = cap;
	t->room = room;
	return 0;
}

/* Sets the cap of @p t to 1 = 1 / 2^0. The limbs that N used are 0 again. */
static void
collatz_tape_one (struct collatz_tape *t)
{
	if (t->limbs > 1)
		mpn_zero(t->cap + 1, t->limbs - 1);
	t->cap[0] = 1;
	t->limbs = 1;
	t->h = 0;
}

int
collatz_tape_init (struct collatz_tape *dest,
                   uint32_t             spacing)
{
	if (!dest || !spacing)
		return EINVAL;

	/* Room for N = 1 and for 3N. */
	struct collatz_tape t = { .spacing = spacing };
	int const e = collatz_tape_room(&t, 2);

	if (e)
		return e;
	*dest = t;
	collatz_tape_rewind(dest);
	return 0;
}

void
collatz_tape_fini (struct collatz_tape *t)
{
	if (!t)
		return;
	free(t->cap);
	t->cap = nullptr;
	t->room = 0;
	t->limbs = 0;
}

void
collatz_tape_rewind (struct collatz_tape *t)
{
	collatz_tape_one(t);
	t->steps = 0;
	t->tame = 0;
	t->spaced = 0;
	/* A step of 2 halvings is allowed before the first step of 2. */
	t->ones = t->spacing;
}

int
collatz_tape_push (struct collatz_tape *t,
                   uint64_t             halvings)
{
	bool const step = halvings == 1 || halvings == 2;

	if (step && t->tame == t->steps) {
		if (t->h + 2 > COLLATZ_TAPE_BITS)
			return ERANGE;
		/* 3N is a limb longer than N at most, and the room stays
		 * larger than N. */
		if (collatz_tape_room(t, t->limbs + 2))
			return ENOMEM;

		/* N <= 2^h, so 3N < 2^(h+2), and c > 2/3 exactly if the bit
		 * h + 1 of 3N is 1. */
		mp_limb_t const high = mpn_mul_1(t->cap, t->cap, t->limbs, 3);
		mp_size_t const at = (mp_size_t)((t->h + 1) / GMP_NUMB_BITS);
		mp_limb_t const bit = (mp_limb_t)1 << (t->h + 1) % GMP_NUMB_BITS;

		if (high)
			t->cap[t->limbs++] = high;

		bool const over = at < t->limbs && (t->cap[at] & bit);

		if (halvings == 1 && over) {
			/* min(1, 3c/2) = 1 */
			collatz_tape_one(t);
			++t->tame;
		} else if (halvings == 1) {
			/* c = 3N / 2^(h+1) */
			++t->h;
			++t->tame;
		} else if (over) {
			/* c = (3N - 2^(h+1)) / 2^(h+2). The bit h + 1 is the
			 * highest bit of 3N, and N stays odd. */
			t->cap[at] &= ~bit;
			while (!t->cap[t->limbs - 1])
				--t->limbs;
			t->h += 2;
			++t->tame;
		}
	}
	if (step && t->spaced == t->steps) {
		if (halvings == 1) {
			if (t->ones < t->spacing)
				++t->ones;
			++t->spaced;
		} else if (t->ones == t->spacing) {
			t->ones = 0;
			++t->spaced;
		}
	}
	++t->steps;
	return 0;
}
