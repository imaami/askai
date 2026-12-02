/** @file bfft.h
 *
 * The binary transforms of the bfft experiments: transforms of a number of
 * a width that is a power of two, like a fast Fourier transform, but with
 * bits and exclusive or. A number is BFFT_LIMBS limbs of 64 bits, the
 * least significant first, and the functions take a pointer to its first
 * limb and its width in bits, a power of two from 2 to BFFT_BITS. The
 * bits of a number above its width are 0, and stay 0.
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

#include <stdint.h>

enum {
	BFFT_BITS  = 256,             /**< the width of a number, at most */
	BFFT_LIMBS = BFFT_BITS / 64,
};

/** Replaces the number @p n of @p bits bits by enc of it. */
extern void
bfft_enc (uint64_t *n,
          unsigned  bits);

/** Replaces the number @p n of @p bits bits by dec of it. */
extern void
bfft_dec (uint64_t *n,
          unsigned  bits);

/** Replaces the number @p n of @p bits bits by reenc of it. */
extern void
bfft_reenc (uint64_t *n,
            unsigned  bits);

/** Replaces the number @p n of @p bits bits by its bits in the reverse
 *  order.
 */
extern void
bfft_rev (uint64_t *n,
          unsigned  bits);

#endif /* ASKAI_SRC_BFFT_H_ */
