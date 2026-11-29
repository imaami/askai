/** @file collatz_word.h
 *
 * The words of Collatz sequences: the halvings of the first steps of a
 * sequence, and the numbers whose sequence starts with them.
 *
 * A step multiplies an odd number by 3, adds 1, and removes the 0 bits at
 * the low end of the product: T(n) = (3n + 1) / 2^v, where v is the
 * halvings of the step. A word is the halvings a_1 to a_K of the first K
 * steps of a sequence, each from 1. K is the steps of the word, and A, the
 * sum of the a_i, is the halvings of the word.
 *
 * For every number n whose sequence starts with the word,
 *
 *     2^A T^K(n) = 3^K n + b
 *
 * and b is the same for all of them: b is 0 for the empty word, and
 * 3b + 2^A for the word with one more step. Those numbers are the odd
 * numbers of one class modulo 2^(A+1): the class of r, where
 *
 *     3^K r = 2^A - b  modulo 2^(A+1)
 *
 * The numbers whose sequence starts with the first K - 1 steps of the word
 * and whose next step is a_K halvings or more are one class modulo 2^A:
 * the tail of the word, the class of r where 3^K r = -b modulo 2^A.
 *
 * d = 2^A - 3^K is positive, or negative, or 0 for the empty word. With
 * d > 0, T^K(n) < n for the numbers n > b / d of the class, and the
 * numbers up to b / d are its exceptions: n = b / d is a number of a
 * cycle, and T^K(n) > n for the smaller ones. For the tail, T^K(n) < n for
 * the numbers n > b / d too, and a smaller number of the tail is an
 * exception or not by the halvings of its own last step. With d < 0,
 * T^K(n) > n for every number of the class. b / d is the rational number
 * whose sequence repeats the word without end.
 *
 * The tree of a word is the words that start with it. A word with d > 0
 * is a leaf. A word with d <= 0 is open: K steps after a number of its
 * class, the number is not less. The words below an open word are that
 * word with one more step of x halvings: open words for the x under some
 * x', and the tail with x' halvings or more, which is a leaf with d > 0.
 * An open word with as many steps as the tree allows is a leaf too. The
 * classes of the leaves are a partition of the class of the first word.
 *
 * A level of a tree is its open words of one number of steps. The share
 * of a class modulo 2^(A+1) among the odd numbers is 2^-A, and the share
 * of a level is the sum over its words. For a number n of those words,
 * T^k(n) > n for every k from one more than the steps of the first word
 * to the steps of the level. Every other number of the class of the first
 * word is in the class of a leaf with d > 0 of as many steps or fewer.
 *
 * A number is limbs of libgmp, as in collatz.h. Only
 * collatz_word_levels_create() allocates memory, and no function of the
 * module assigns to errno.
 */
#ifndef ASKAI_SRC_COLLATZ_WORD_H_
#define ASKAI_SRC_COLLATZ_WORD_H_

#include <gmp.h>
#include <stdint.h>

enum {
	/** steps of a word, at most */
	COLLATZ_WORD_STEPS = 2048,
	/** bits of the modulus of the class of a word, at most: one more than
	 *  the halvings of the word */
	COLLATZ_WORD_BITS  = 4096,
	/** limbs of a number of this module, at most. b is less than
	 *  2^A (3/2)^K, which is under 5296 bits. A number that
	 *  collatz_word_descent() multiplies is less than b + 2^(A+1), each
	 *  of its K steps makes it at most (3/2) times as long plus 1, and
	 *  the product of a step is 2 bits longer: under 6500 bits. */
	COLLATZ_WORD_LIMBS = 128,
};

/** A word, as the numbers of the equation 2^A T^K(n) = 3^K n + b. The
 *  limbs above the limbs of a number are 0.
 */
struct collatz_word {
	uint32_t  steps;     //!< K
	uint32_t  halvings;  //!< A
	mp_size_t b_limbs;   //!< limbs of b, 0 for the empty word
	mp_size_t p_limbs;   //!< limbs of 3^K
	mp_limb_t b[COLLATZ_WORD_LIMBS];
	mp_limb_t p[COLLATZ_WORD_LIMBS];
};

/** How the numbers of a class compare with their numbers K steps later
 *  (collatz_word_descent()): bits.
 */
enum collatz_word_descent : uint8_t {
	COLLATZ_WORD_KEPT  = 1,  //!< T^K(n) >= n: n is an exception
	COLLATZ_WORD_CYCLE = 2,  //!< T^K(n) = n
	COLLATZ_WORD_ABOVE = 4,  //!< n > b / d: no greater number of the
	                         //!< class is an exception
};

/** Returns the empty word. */
static inline struct collatz_word
collatz_word (void)
{
	return (struct collatz_word){
		.p_limbs = 1,
		.p       = { 1 },
	};
}

/**
 * Appends a step of @p halvings halvings to the word @p w. Returns 0, or
 * ERANGE and leaves @p w unchanged if @p halvings is 0, the word is
 * COLLATZ_WORD_STEPS steps long, or its halvings would be over
 * COLLATZ_WORD_BITS - 1.
 */
extern int
collatz_word_push (struct collatz_word *w,
                   uint32_t             halvings);

/** Returns 1, 0 or -1 as d = 2^A - 3^K of @p w is positive, 0 or negative. */
extern int
collatz_word_sign (struct collatz_word const *w);

/**
 * Stores the absolute value of d = 2^A - 3^K of @p w in the limbs at
 * @p d, which are COLLATZ_WORD_LIMBS. Returns the number of limbs, 0 for
 * d = 0.
 */
extern mp_size_t
collatz_word_gap (struct collatz_word const *w,
                  mp_ptr                     d);

/**
 * Stores the least number of the class of @p w in the limbs at @p r,
 * which are COLLATZ_WORD_LIMBS: of the class modulo 2^(A+1) of the numbers
 * whose sequence starts with the word, or with @p tail of the class modulo
 * 2^A of the tail of the word, which is at least one step long then.
 * Returns the number of limbs.
 */
extern mp_size_t
collatz_word_class (struct collatz_word const *w,
                    bool                       tail,
                    mp_ptr                     r);

/**
 * Computes the K steps of @p w from the odd number @p n of @p limbs
 * limbs, a number of the class or of the tail of @p w with d > 0 that is
 * less than b / d + 2^(A+1). Returns the bits of enum collatz_word_descent
 * that are so for @p n.
 */
extern unsigned
collatz_word_descent (struct collatz_word const *w,
                      mp_srcptr                  n,
                      mp_size_t                  limbs);

/** The leaves of the tree of a word, one after the other
 *  (collatz_word_tree_next()), in the order of the words: a word before
 *  the words that start with it, and a step of fewer halvings first.
 */
struct collatz_word_tree {
	struct collatz_word root;  //!< the first word
	uint32_t most;      //!< steps of the longest words of the tree
	uint32_t steps;     //!< steps of the word of the leaf
	uint32_t halvings;  //!< halvings of that word, at least so many if
	                    //!< the leaf is a tail
	uint8_t  down;      //!< bool: d > 0 for the word of the leaf
	uint8_t  tail;      //!< bool: the leaf is the tail of its word
	uint8_t  begun;     //!< bool: collatz_word_tree_next() ran
	uint8_t  ended;     //!< bool: the last leaf is past
	/** The halvings of each step of the word of the leaf. */
	uint16_t word[COLLATZ_WORD_STEPS];
	/** bits[k] is the length of 3^k in bits, for the k from the steps of
	 *  the first word to most + 1. The last two entries are not used:
	 *  with them, the struct ends without padding. */
	uint16_t bits[COLLATZ_WORD_STEPS + 4];
};

/**
 * Initializes @p dest as the tree of a word, with words of up to @p depth
 * steps more: the word is the @p steps halvings at @p halvings, written
 * @p repeat times in a row. Returns 0, or ERANGE if a step is 0 halvings,
 * or the word is over COLLATZ_WORD_STEPS - @p depth steps or over
 * COLLATZ_WORD_BITS - 1 halvings.
 */
extern int
collatz_word_tree_init (struct collatz_word_tree *dest,
                        uint32_t const           *halvings,
                        size_t                    steps,
                        uint32_t                  repeat,
                        uint32_t                  depth);

/**
 * Moves @p t to its next leaf: the members steps, halvings, down, tail and
 * word describe it. Returns false after the last leaf.
 */
extern bool
collatz_word_tree_next (struct collatz_word_tree *t);

/** Returns the word of the leaf of @p t. */
extern struct collatz_word
collatz_word_tree_word (struct collatz_word_tree const *t);

/** The levels of a tree, one after the other
 *  (collatz_word_levels_next()): the count and the share of the open
 *  words of each number of steps. A number of the levels is width limbs,
 *  with zeros above its highest 1 bit.
 */
struct collatz_word_levels {
	/** The tree, which is not changed and outlives the levels. */
	struct collatz_word_tree const *tree;
	/** The counts of the open words of the level by their halvings: the
	 *  number at counts + i * width is the count of the words of i
	 *  halvings more than the first word. After them, four numbers:
	 *  two for the next level, count and share. */
	mp_limb_t *counts;
	mp_limb_t *count;   //!< the count of the open words of the level
	/** The share of the level is share / 2^exponent. share is odd, or 0
	 *  with exponent 0 for a level without words. */
	mp_limb_t *share;
	uint32_t   exponent;
	uint32_t   width;   //!< limbs of a number
	uint32_t   rows;    //!< numbers of counts before the four
	uint32_t   steps;   //!< steps of the words of the level
};

/**
 * Returns the levels of the tree @p tree before its first level, in
 * allocated memory. Returns nullptr and stores ENOMEM in @p *e if memory
 * runs out.
 */
extern struct collatz_word_levels *
collatz_word_levels_create (struct collatz_word_tree const *tree,
                            int                            *e);

/** Frees the levels @p *p_levels and sets @p *p_levels to nullptr. */
extern void
collatz_word_levels_destroy (struct collatz_word_levels **p_levels);

/**
 * Moves @p l to the next level: the members steps, count, share and
 * exponent describe it. Returns false after the level of the longest words
 * of the tree.
 */
extern bool
collatz_word_levels_next (struct collatz_word_levels *l);

#endif /* ASKAI_SRC_COLLATZ_WORD_H_ */
