/** @file numeral.h
 *
 * The text of whole numbers of up to NUMERAL_BITS bits. A number is
 * NUMERAL_LIMBS limbs of 64 bits, the least significant first, and the
 * functions take a pointer to the first limb of a number. The
 * notation is the one that strtoll() reads with the base 0, without a +
 * sign: hexadecimal after 0x, binary after 0b, octal after 0, else
 * decimal. The plugins debruijn.so and bfft.so read and print their
 * numbers with these functions, so the output of one is the input of the
 * other. libgmp converts the digits of a number of more than 64 bits, with
 * its functions for limbs, which allocate no memory for numbers of this
 * size. No function of the module assigns to errno.
 */
#ifndef ASKAI_SRC_NUMERAL_H_
#define ASKAI_SRC_NUMERAL_H_

#include <stdint.h>

#include "cstr_view.h"

enum {
	NUMERAL_BITS  = 256,               /**< bits of a number, at most */
	NUMERAL_LIMBS = NUMERAL_BITS / 64,
};

/** The digits of a number and a NUL: at most the NUMERAL_BITS binary
 *  digits of a number.
 */
struct numeral_text {
	char text[NUMERAL_BITS + 1];
};

/** Returns the bit width of the number @p n: 0 for 0, else the index of
 *  its highest set bit plus 1.
 */
extern unsigned
numeral_width (uint64_t const *n);

/** Stores in @p n the number whose @p bits lowest bits are set, for
 *  @p bits from 0 to NUMERAL_BITS.
 */
extern void
numeral_ones (uint64_t *n,
              unsigned  bits);

/** Returns the base of the prefix of the number at the start of @p text,
 *  after white space and a minus sign: 16 for 0x, 2 for 0b and 8 for a 0
 *  before a digit. Returns 0 for a number without a prefix, such as 0.
 */
extern unsigned
numeral_base (struct cstr_view text);

/**
 * Reads the number @p text into @p n, in the notation that strtoll() reads
 * in the base @p base: 0, 2, 8, 10 or 16. White space can precede the
 * number, but a + sign cannot. With the base 0, the prefix of the number
 * is the base. A number in the base 16 can start with 0x, and one in the
 * base 2 with 0b. A negative number stands for its two's complement in
 * @p bits bits, from 1 to NUMERAL_BITS.
 *
 * Returns 0, or EINVAL if @p text is not one number from its start to its
 * end, EDOM for a negative number of any size if @p bits is 0, ERANGE for
 * another number of more than NUMERAL_BITS bits, or EOVERFLOW for a
 * negative number under -2^(bits-1), whose two's complement does not fit
 * in @p bits bits. After an error, @p n is 0.
 */
extern int
numeral_read (uint64_t        *n,
              struct cstr_view text,
              unsigned         base,
              unsigned         bits);

/** Returns the digits of the number @p n in the base 2^@p shift, where
 *  @p shift is 1 or 4, with zeros before them up to @p digits digits, from
 *  1 to NUMERAL_BITS / @p shift. A number that has more digits is returned
 *  with all its digits.
 */
extern struct numeral_text
numeral_digits (uint64_t const *n,
                unsigned        shift,
                unsigned        digits);

/** Returns the decimal digits of the number @p n. */
extern struct numeral_text
numeral_decimal (uint64_t const *n);

#endif /* ASKAI_SRC_NUMERAL_H_ */
