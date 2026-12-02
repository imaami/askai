/** @file collatz_tape.h
 *
 * Two languages of the halvings of the steps of a Collatz sequence, read
 * one step at a time.
 *
 * A step multiplies an odd number by 3, adds 1, and removes the 0 bits at
 * the low end of the product. The count of those bits is the halvings of
 * the step. The halvings of the steps of a sequence in their order are its
 * tape, and a start of a tape is a word (collatz_word.h).
 *
 * Tame: the cap rule of the rStation paper collatz_168, Section 6. A cap c
 * is 1 before the first step. A step of 1 halving makes c = min(1, 3c / 2).
 * A step of 2 halvings needs c > 2/3 and makes c = (3c - 2) / 4. A step of
 * 3 or more halvings ends the tame start of a tape, and so does a step of
 * 2 halvings at c < 2/3. c is N / 2^h with an odd N, so c is never 2/3. A
 * sequence whose whole tape is tame would be a tame divergent sequence of
 * that paper.
 *
 * Protected with the spacing k: a step of 3 or more halvings ends the
 * protected start of a tape, and so does a step of 2 halvings after an
 * earlier step of 2 halvings with fewer than k steps of 1 halving between
 * them.
 *
 * After a step of 2 halvings, c is under 1/4, so the next 3 steps of a tame
 * start are 1 halving each. Of g tame steps, at most (g + 3) / 4 are 2
 * halvings, so h is at most 1.25 g + 1 after them. Each step makes the
 * number more than 3 / 2^v times as large, where v is its halvings, so the
 * g steps make it more than 2^(0.3349 g - 0.75) times as large.
 *
 * A number is limbs of libgmp, as in collatz.h. No function of the module
 * allocates memory or assigns to errno.
 */
#ifndef ASKAI_SRC_COLLATZ_TAPE_H_
#define ASKAI_SRC_COLLATZ_TAPE_H_

#include <gmp.h>
#include <stdint.h>

enum {
	/** bits of N, at most. h is at most 1.25 g + 1 after g tame steps,
	 *  and a step needs h + 2 bits, so N fits for at least 419428 tame
	 *  steps. */
	COLLATZ_TAPE_BITS  = 1 << 19,
	COLLATZ_TAPE_LIMBS = COLLATZ_TAPE_BITS / GMP_NUMB_BITS,
};

/** The steps of a tape that were read, and the first steps of them that
 *  are in each language. The limbs at and above cap + limbs are 0.
 */
struct collatz_tape {
	uint64_t  steps;      //!< steps read
	uint64_t  tame;       //!< first steps that are tame
	uint64_t  spaced;     //!< first steps that are protected
	uint64_t  h;          //!< the cap c is N / 2^h
	mp_size_t limbs;      //!< limbs of N
	uint32_t  spacing;    //!< k
	uint32_t  ones;       //!< steps of 1 halving since the last step of
	                      //!< 2 halvings, at most k
	mp_limb_t cap[COLLATZ_TAPE_LIMBS];  //!< N
};

/**
 * Initializes @p dest as a tape of no steps, with the spacing @p spacing
 * for the protected words. Returns 0, or EINVAL if @p dest is nullptr or
 * @p spacing is 0.
 */
extern int
collatz_tape_init (struct collatz_tape *dest,
                   uint32_t             spacing);

/**
 * Makes @p t a tape of no steps again, with its spacing. The work is a
 * step for each limb of N.
 */
extern void
collatz_tape_rewind (struct collatz_tape *t);

/**
 * Reads a step of @p halvings halvings into @p t. Returns 0, or ERANGE
 * and leaves @p t unchanged if N would be over COLLATZ_TAPE_BITS bits.
 */
extern int
collatz_tape_push (struct collatz_tape *t,
                   uint64_t             halvings);

#endif /* ASKAI_SRC_COLLATZ_TAPE_H_ */
