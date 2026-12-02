/** @file numeral.h
 *
 * The text of whole numbers of any size. A number is limbs of 64 bits, the
 * least significant first, and a function takes a pointer to its first limb
 * and the number of its limbs. The notation is the one that strtoll()
 * reads with the base 0, without a + sign: hexadecimal after 0x, binary
 * after 0b, octal after 0, else decimal. askai prints the numbers of
 * records with these functions (src/pipe.h), and the plugins debruijn.so
 * and bfft.so read theirs with them, so the output of one tool is the input
 * of another. libgmp converts the digits, with its functions for limbs,
 * which stay fast for numbers of millions of bits. No function of the
 * module assigns to errno.
 */
#ifndef ASKAI_SRC_NUMERAL_H_
#define ASKAI_SRC_NUMERAL_H_

#include <stddef.h>
#include <stdint.h>

#include "cstr_view.h"

struct dstr;

/** Returns the bit width of the number of @p len limbs at @p n: 0 for 0,
 *  else the index of its highest set bit plus 1.
 */
extern size_t
numeral_width (uint64_t const *n,
               size_t          len);

/** Stores in the @p len limbs at @p n the number whose @p bits lowest bits
 *  are set, for @p bits up to 64 times @p len.
 */
extern void
numeral_ones (uint64_t *n,
              size_t    len,
              size_t    bits);

/** Returns the base of the prefix of the number at the start of @p text,
 *  after white space and a minus sign: 16 for 0x, 2 for 0b and 8 for a 0
 *  before a digit. Returns 0 for a number without a prefix, such as 0.
 */
extern unsigned
numeral_base (struct cstr_view text);

/** Returns the limbs that numeral_read() needs at most for the text
 *  @p text, whose digits are 4 bits each at most.
 */
static inline size_t
numeral_limbs (struct cstr_view text)
{
	return text.len / 16 + 1;
}

/**
 * Reads the number @p text into the @p max limbs at @p n, in the notation
 * that strtoll() reads in the base @p base: 0, 2, 8, 10 or 16. White space
 * can precede the number, but a + sign cannot. With the base 0, the prefix
 * of the number is the base. A number in the base 16 can start with 0x,
 * and one in the base 2 with 0b. A negative number stands for its two's
 * complement in @p bits bits, at most 64 times @p max.
 *
 * Stores the limbs of the number in @p *len, without zero limbs above them,
 * and the limbs at @p n from @p *len to @p max are 0. Returns 0, or EINVAL
 * if @p text is not one number from its start to its end, EDOM for a
 * negative number if @p bits is 0, ERANGE for a number of more than @p max
 * limbs, or for @p bits over 64 times @p max, EOVERFLOW for a negative
 * number under -2^(bits-1), whose two's complement does not fit in @p bits
 * bits, or ENOMEM. After an error, @p *len and the limbs are 0.
 */
extern int
numeral_read (uint64_t        *n,
              size_t           max,
              size_t          *len,
              struct cstr_view text,
              unsigned         base,
              size_t           bits);

/** Appends to @p out the digits of the number of @p len limbs at @p n in the
 *  base @p base, 2, 10 or 16, with zeros before them up to @p digits
 *  digits, and at least one digit. Returns 0 or ENOMEM.
 */
extern int
numeral_print (uint64_t const *n,
               size_t          len,
               unsigned        base,
               size_t          digits,
               struct dstr    *out);

/* The plugins debruijn.so and bfft.so print their numbers of up to 256
 * bits with the two functions below, until they write records. */

enum {
	NUMERAL_BITS  = 256,
	NUMERAL_LIMBS = NUMERAL_BITS / 64,
};

/** The digits of a number of NUMERAL_LIMBS limbs and a NUL. */
struct numeral_text {
	char text[NUMERAL_BITS + 1];
};

/** Returns the digits of the number @p n of NUMERAL_LIMBS limbs in the base
 *  2^@p shift, where @p shift is 1 or 4, with zeros before them up to
 *  @p digits digits, from 1 to NUMERAL_BITS / @p shift.
 */
extern struct numeral_text
numeral_digits (uint64_t const *n,
                unsigned        shift,
                unsigned        digits);

/** Returns the decimal digits of the number @p n of NUMERAL_LIMBS limbs. */
extern struct numeral_text
numeral_decimal (uint64_t const *n);

#endif /* ASKAI_SRC_NUMERAL_H_ */
