/** @file collatz.h
 *
 * The groups of 1 bits in the numbers of a Collatz sequence, and the
 * events between neighbouring groups when a number is multiplied by 3.
 *
 * A group is a maximal run of 1 bits. A group of L bits whose lowest
 * bit is bit p, multiplied by 3 without the rest of the number, is
 *
 *     L = 1:   1 1                at bits p+1 and p
 *     L >= 2:  1 0 1^(L-2) 0 1    at bits p+L+1 to p
 *
 * This is the image of the group. It is 1 or 2 bits wider than the
 * group. A carry that enters the group adds 1 at bit p, and the image
 * is
 *
 *     L >= 1:  1 0 1^(L-1) 0      at bits p+L+1 to p
 *
 * which is 2 bits wider than the group for every L. The + 1 of 3n + 1
 * is a carry that enters the lowest group.
 *
 * The event at the gap of g zero bits between a group and the group
 * above it, where the image of the lower group is x bits wider than
 * the group:
 *
 *     g > x  free   at least one 0 bit is left between the images
 *     g = x  touch  the top bit of the lower image is next to the
 *                   lowest bit of the upper image: one run of 1 bits
 *     g < x  carry  the top bit of the lower image and the lowest bit
 *                   of the upper image are the same bit; the sum is 0
 *                   there, and a carry enters the upper group
 *
 * A lone bit (L = 1) carries only after a carry entered it. A carry
 * crosses a stretch of alternating bits in this way.
 *
 * A number is limbs of libgmp, as the mpn functions of libgmp read
 * them: @p n points to the lowest limb and @p limbs is the number of
 * limbs. A number is positive, and its highest limb is not 0. The
 * functions check none of this, allocate nothing and do not change
 * errno.
 */
#ifndef ASKAI_SRC_COLLATZ_H_
#define ASKAI_SRC_COLLATZ_H_

#include <gmp.h>
#include <stdbit.h>
#include <stdint.h>

static_assert(GMP_NAIL_BITS == 0, "every bit of a limb is a bit of the number");

/** The counts of one number: X(ID, name). The counts of the gaps are in
 *  the order of enum collatz_event. The counts after relay are the terms
 *  of the product that the other counts do not contain (struct
 *  collatz_step).
 */
#define COLLATZ_TALLY_LIST(X)                                       \
        X(BITS,   "bits")    /* length */                           \
        X(ONES,   "ones")    /* 1 bits */                           \
        X(GROUPS, "groups")                                         \
        X(LONE,   "lone")    /* groups of one bit */                \
        X(FREE,   "free")    /* gaps by event */                    \
        X(TOUCH,  "touch")                                          \
        X(CARRY,  "carry")                                          \
        X(RELAY,  "relay")   /* carries out of a lone bit */        \
        X(LONE0,  "lone0")   /* lone bits that no carry enters */   \
        X(MIDDLE, "middle")  /* images with a middle run of 1s */   \
        X(EXTRA,  "extra")   /* extra width of the top group */

#define COLLATZ_TALLY_ENUM(id, ...) COLLATZ_TALLY_##id,
enum collatz_tally : uint8_t {
	COLLATZ_TALLY_LIST(COLLATZ_TALLY_ENUM)
	COLLATZ_TALLIES,
};
#undef COLLATZ_TALLY_ENUM

/** The event at the gap above a group: the index of its count. */
enum collatz_event : uint32_t {
	COLLATZ_FREE  = COLLATZ_TALLY_FREE,
	COLLATZ_TOUCH = COLLATZ_TALLY_TOUCH,
	COLLATZ_CARRY = COLLATZ_TALLY_CARRY,
};

/** A group, the gap above it, and the event at that gap. */
struct collatz_group {
	uint64_t           pos;      //!< position of the lowest bit
	uint64_t           len;      //!< number of 1 bits
	uint64_t           gap;      //!< number of 0 bits above, 0 at the top
	uint64_t           extra;    //!< the image is wider by this many bits
	enum collatz_event event;    //!< COLLATZ_FREE at the top group
	uint32_t           carried;  //!< bool: a carry enters at the lowest bit
};

/**
 * The counts of one number, and the product 3n or 3n + 1 as far as the
 * groups of n determine it without a multiplication. The four properties
 * of the product are sums of the counts:
 *
 *     bits   = bits + extra
 *     ones   = ones + lone0 - carry
 *     groups = groups + middle + free - lone0 - carry, and 1 more in 3n
 *
 * Length: the top bit of the product is the top bit of the highest image,
 * and extra is the extra width of that image.
 *
 * 1 bits: an image that is 2 bits wider than its group is as many 1 bits
 * as the group, and an image that is 1 bit wider is one more: the image
 * of a lone bit that no carry enters, which lone0 counts. A carry at the
 * gap above an image removes the top bit of the image.
 *
 * Groups: the middle run 1^(L-2) or 1^(L-1) of an image is between two
 * 0 bits. middle counts the images with such a run: of a group of 3 or
 * more bits, and of a group of 2 bits that a carry enters. The top bit of
 * an image that is 2 bits wider than its group is above a 0 bit, and it
 * is the lowest bit of a run unless a carry removes it. The lowest bit of
 * an image is 1 when no carry enters. It is the lowest bit of a run above
 * a free gap and in the lowest group; above a touch it is in the run of
 * the top bit below it.
 *
 * Lowest 1 bit: it is in the lowest image that is not 0.
 */
struct collatz_step {
	uint64_t tally[COLLATZ_TALLIES];
	uint64_t bits;    //!< length of the product
	uint64_t ones;    //!< 1 bits of the product
	uint64_t groups;  //!< groups of the product
	uint64_t low;     //!< position of the lowest 1 bit of the product
};

/** Returns the length of @p n in bits. */
static inline uint64_t
collatz_bits (mp_srcptr n,
              mp_size_t limbs)
{
	return (uint64_t)limbs * GMP_NUMB_BITS
	       - stdc_leading_zeros(n[limbs - 1]);
}

/**
 * Returns the lowest group of @p n. With @p carried, a carry enters the
 * group: the + 1 of 3n + 1, where n is odd.
 */
extern struct collatz_group
collatz_group (mp_srcptr n,
               mp_size_t limbs,
               bool      carried);

/**
 * Replaces the group @p g of @p n by the group above it. Returns false
 * at the top group, which is left unchanged.
 */
extern bool
collatz_group_next (struct collatz_group *g,
                    mp_srcptr             n,
                    mp_size_t             limbs);

/**
 * Counts the groups and the events of @p n, and computes four properties
 * of the product from them: of 3n + 1 with @p plus, where n is odd, and
 * of 3n without it.
 */
extern struct collatz_step
collatz_step (mp_srcptr n,
              mp_size_t limbs,
              bool      plus);

/**
 * Returns true if the product of a multiplication is what @p s computed
 * from the groups of the number before it. @p next is the step of the
 * product without the @p low 0 bits at its low end.
 */
static inline bool
collatz_step_agrees (struct collatz_step const *s,
                     struct collatz_step const *next,
                     uint64_t                   low)
{
	return next->tally[COLLATZ_TALLY_BITS] + low == s->bits
	       && next->tally[COLLATZ_TALLY_ONES] == s->ones
	       && next->tally[COLLATZ_TALLY_GROUPS] == s->groups
	       && low == s->low;
}

/**
 * Stores 3n + @p plus in the @p limbs + 1 limbs at @p m, which do not
 * overlap @p n. Returns the number of limbs of the product.
 */
extern mp_size_t
collatz_multiply (mp_ptr    m,
                  mp_srcptr n,
                  mp_size_t limbs,
                  bool      plus);

/**
 * Stores @p m shifted right by @p low bits in the limbs at @p n. @p low
 * is less than the length of @p m. @p n can be @p m. Returns the number
 * of limbs of the result.
 */
extern mp_size_t
collatz_shift (mp_ptr    n,
               mp_srcptr m,
               mp_size_t limbs,
               uint64_t  low);

#endif /* ASKAI_SRC_COLLATZ_H_ */
