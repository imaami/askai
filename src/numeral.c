/** @file numeral.c
 *
 * The text of whole numbers of up to NUMERAL_BITS bits (numeral.h).
 */
#include <ctype.h>
#include <errno.h>
#include <gmp.h>
#include <inttypes.h>
#include <stdbit.h>
#include <stdckdint.h>
#include <string.h>

#include "compat.h"
#include "numeral.h"
#include "util.h"

static_assert(GMP_NAIL_BITS == 0 && GMP_NUMB_BITS <= 64, "the limbs of libgmp");

unsigned
numeral_width (uint64_t const *n)
{
	unsigned limb = NUMERAL_LIMBS - 1;
	while (limb && !n[limb])
		--limb;
	return 64U * limb + stdc_bit_width(n[limb]);
}

void
numeral_ones (uint64_t *n,
              unsigned  bits)
{
	for (unsigned limb = 0; limb < NUMERAL_LIMBS; ++limb) {
		unsigned const part = bits < 64U ? bits : 64U;
		n[limb] = part ? UINT64_MAX >> (64U - part) : 0;
		bits -= part;
	}
}

/* Drops the white space that strtoll() skips from the start of @p text. */
static struct cstr_view
numeral_space (struct cstr_view text)
{
	while (text.len && isspace((unsigned char)*text.data)) {
		++text.data;
		--text.len;
	}
	return text;
}

unsigned
numeral_base (struct cstr_view text)
{
	text = numeral_space(text);
	if (text.len && *text.data == '-')
		text = cstr_view_slice(text, 1, SIZE_MAX);
	if (text.len < 2 || *text.data != '0')
		return 0;
	switch (text.data[1]) {
	case 'x':
	case 'X':
		return 16;
	case 'b':
	case 'B':
		return 2;
	default:
		return isdigit((unsigned char)text.data[1]) ? 8 : 0;
	}
}

int
numeral_read (uint64_t        *n,
              struct cstr_view text,
              unsigned         base,
              unsigned         bits)
{
	/* The digits of a number of 256 bits in each base, at most. */
	static_assert(NUMERAL_BITS == 256, "the digits of each base");
	static uint16_t const most[] = { [2] = 256, [8] = 86, [10] = 78, [16] = 64 };
	memset(n, 0, NUMERAL_LIMBS * sizeof *n);
	text = numeral_space(text);
	bool const negative = text.len && *text.data == '-';
	text = cstr_view_slice(text, negative, SIZE_MAX);
	/* A prefix is 0x or 0b before a digit of its base. Without the digit,
	 * strtoll() reads the 0 alone, and the letter ends the number. */
	if (text.len > 2 && *text.data == '0') {
		char const letter = (char)(text.data[1] | 0x20);
		unsigned const prefix = 16U * (letter == 'x') + 2U * (letter == 'b');
		if (prefix && (!base || base == prefix) &&
		    util_hex_digit((unsigned char)text.data[2]) < prefix) {
			base = prefix;
			text = cstr_view_slice(text, 2, SIZE_MAX);
		}
	}
	if (!base)
		base = text.len && *text.data == '0' ? 8 : 10;
	if (!text.len)
		return EINVAL;
	/* low is the number while it fits in 64 bits. digits is the digit
	 * values without the zeros before them, which libgmp converts if the
	 * number is over 64 bits. */
	unsigned char digits[NUMERAL_BITS];
	size_t count = 0;
	uint64_t low = 0;
	bool wide = false;
	bool over = false;
	for (size_t i = 0; i < text.len; ++i) {
		unsigned const digit = util_hex_digit((unsigned char)text.data[i]);
		if (digit >= base)
			return EINVAL;
		if (!count && !digit)
			continue;
		if (count == most[base])
			over = true;
		else
			digits[count++] = (unsigned char)digit;
		wide = wide || ckd_mul(&low, low, base) || ckd_add(&low, low, digit);
	}
	if (over)
		return negative && !bits ? EDOM : ERANGE;
	n[0] = low;
	if (wide) {
		/* The most digits of a base are a number under 2^260.
		 * mpn_set_str() needs one limb more than the number. */
		mp_limb_t limbs[(260 + GMP_NUMB_BITS - 1) / GMP_NUMB_BITS + 1];
		mp_size_t const used = mpn_set_str(limbs, digits, count, (int)base);
		n[0] = 0;
		for (mp_size_t k = 0; k < used; ++k) {
			unsigned const bit = (unsigned)k * GMP_NUMB_BITS;
			if (bit < NUMERAL_BITS) {
				n[bit >> 6U] |= (uint64_t)limbs[k] << (bit & 63U);
			} else if (limbs[k]) {
				memset(n, 0, NUMERAL_LIMBS * sizeof *n);
				return negative && !bits ? EDOM : ERANGE;
			}
		}
	}
	if (!negative || !numeral_width(n))
		return 0;
	int e = EDOM;
	if (bits) {
		/* 2^bits minus the number is the number minus 1 with its bits
		 * inverted, if the number minus 1 is under 2^(bits-1). */
		for (unsigned limb = 0; limb < NUMERAL_LIMBS && !n[limb]--; ++limb)
			;
		e = EOVERFLOW;
		if (numeral_width(n) < bits) {
			uint64_t ones[NUMERAL_LIMBS];
			numeral_ones(ones, bits);
			for (unsigned limb = 0; limb < NUMERAL_LIMBS; ++limb)
				n[limb] = ~n[limb] & ones[limb];
			return 0;
		}
	}
	memset(n, 0, NUMERAL_LIMBS * sizeof *n);
	return e;
}

struct numeral_text
numeral_digits (uint64_t const *n,
                unsigned        shift,
                unsigned        digits)
{
	unsigned const most = NUMERAL_BITS / shift;
	unsigned const needed = (numeral_width(n) + shift - 1U) / shift;
	uint64_t const mask = (UINT64_C(1) << shift) - 1U;
	if (digits > most)
		digits = most;
	struct numeral_text ret = {};
	/* From the last digit back, 64 / shift digits of each limb. */
	char *at = &ret.text[needed > digits ? needed : digits];
	for (unsigned limb = 0; at > ret.text; ++limb) {
		uint64_t value = n[limb];
		for (unsigned i = 0; i < 64U / shift && at > ret.text; ++i, value >>= shift)
			*--at = "0123456789abcdef"[value & mask];
	}
	return ret;
}

struct numeral_text
numeral_decimal (uint64_t const *n)
{
	struct numeral_text ret = {};
	if (numeral_width(n) <= 64U) {
		uint32_t len = 0;
		util_text_printf_(&len, ret.text, sizeof ret.text, "%" PRIu64, n[0]);
		return ret;
	}
	/* The limbs of libgmp can be narrower than 64 bits. The top limb
	 * that mpn_get_str() reads must not be 0. */
	mp_limb_t limbs[NUMERAL_BITS / GMP_NUMB_BITS];
	mp_size_t used = 0;
	for (unsigned k = 0; k < array_size(limbs); ++k) {
		unsigned const bit = k * GMP_NUMB_BITS;
		limbs[k] = (mp_limb_t)(n[bit >> 6U] >> (bit & 63U));
		if (limbs[k])
			used = (mp_size_t)k + 1;
	}
	/* mpn_get_str() writes digit values, the highest first, and can
	 * write zeros before them. It needs one byte more than the digits. */
	unsigned char digits[sizeof ret.text];
	size_t const count = mpn_get_str(digits, 10, limbs, used);
	size_t zeros = 0;
	while (zeros + 1 < count && !digits[zeros])
		++zeros;
	for (size_t i = zeros; i < count; ++i)
		ret.text[i - zeros] = (char)('0' + digits[i]);
	return ret;
}
