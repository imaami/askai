/** @file bfft.h
 *
 * The binary transforms of the bfft experiments: transforms of a number of
 * a width that is a power of two, like a fast Fourier transform, but with
 * bits and exclusive or. A number is limbs of 64 bits, the least
 * significant first, and the functions take a pointer to its first limb
 * and its width in bits, a power of two from 2 on. A number of up to 64
 * bits is one limb, and its bits above its width are 0, and stay 0. A
 * wider number is width / 64 limbs, and the functions use as many limbs at
 * scratch.
 *
 * The even bits of a number of 2k bits are its bits 0, 2, 4 and so on, as
 * a number of k bits, and its odd bits are its bits 1, 3, 5 and so on.
 * - enc: the low k bits of the result are the even bits xor the odd bits,
 *   and the high k bits are enc of the odd bits. enc of 1 bit is the bit.
 *   This is the transform of bfft_enc_N() of the bfft experiments, a
 *   binary Haar wavelet transform.
 * - dec: the inverse of enc.
 * - reenc: as enc, but the low k bits are reenc of the even bits xor the
 *   odd bits, as bfft_reenc_N() of the bfft experiments. reenc is its own
 *   inverse. Bit i of the result is the xor of the bits j of the number
 *   whose index j has a 1 bit wherever the index i, reversed in
 *   log2(width) bits, has one: the binary Moebius transform in the order
 *   of the bit-reversed indexes.
 * - rev: the bits in the reverse order.
 */
#ifndef ASKAI_SRC_BFFT_H_
#define ASKAI_SRC_BFFT_H_

#include <stddef.h>
#include <stdint.h>

/** A transform of bfft.h: it replaces the number at @p n of @p bits bits by
 *  the transform of it, and uses @p scratch for a number of more than 64
 *  bits.
 */
typedef void bfft_fn (uint64_t *n,
                      size_t    bits,
                      uint64_t *scratch);

/** enc. */
extern bfft_fn bfft_enc;

/** dec. */
extern bfft_fn bfft_dec;

/** reenc. */
extern bfft_fn bfft_reenc;

/** The bits in the reverse order. */
extern bfft_fn bfft_rev;

#endif /* ASKAI_SRC_BFFT_H_ */
