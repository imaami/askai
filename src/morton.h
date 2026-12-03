/** @file morton.h
 *
 * The Morton code of two whole numbers, and the inverse. The code of x and
 * y alternates their bits: bit i of x is bit 2i of the code, and bit i of y
 * is bit 2i + 1. So the code is M(x) + 2 M(y), where M(x) is the number of
 * the Moser-de Bruijn sequence whose base-4 digits are the binary digits of
 * x. The even bits of a number make x, and its odd bits make y, so every
 * number is the code of one x and one y. The code is also the index of the
 * point (x, y) on the Z-order curve.
 *
 * A number is limbs of 64 bits, the least significant first. The functions
 * for a word do the same within each group of bits of the word, for the
 * transforms of bfft.h.
 */
#ifndef ASKAI_SRC_MORTON_H_
#define ASKAI_SRC_MORTON_H_

#include <stddef.h>
#include <stdint.h>

/** Returns @p d with the bits of the low half of each group of @p bits bits
 *  at the even bits of the group, and the bits of the high half at the odd
 *  bits: the code of the two halves. @p bits is a power of two from 2 to
 *  64.
 */
extern uint64_t
morton_word_interleave (uint64_t d,
                        unsigned bits);

/** The inverse of morton_word_interleave(): returns @p d with the even bits
 *  of each group of @p bits bits in the low half of the group, and the odd
 *  bits in the high half.
 */
extern uint64_t
morton_word_deinterleave (uint64_t d,
                          unsigned bits);

/** Stores at @p z the 2 * @p len limbs of the code of the numbers of
 *  @p len limbs at @p x and @p y. The limbs at @p z overlap neither number.
 */
extern void
morton_interleave (uint64_t       *z,
                   uint64_t const *x,
                   uint64_t const *y,
                   size_t          len);

/** Stores at @p x and @p y the @p len limbs of the even bits and of the odd
 *  bits of the number of 2 * @p len limbs at @p z. The limbs at @p z
 *  overlap neither result.
 */
extern void
morton_deinterleave (uint64_t       *x,
                     uint64_t       *y,
                     uint64_t const *z,
                     size_t          len);

#endif /* ASKAI_SRC_MORTON_H_ */
