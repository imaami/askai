/** @file numeral.c
 *
 * The text of whole numbers of up to NUMERAL_BITS bits (numeral.h). The
 * arithmetic of a number of more than 64 bits works on the 32-bit halves
 * of its limbs, so that no product or quotient needs more than 64 bits.
 */
#include <ctype.h>
#include <errno.h>
#include <stdbit.h>
#include <string.h>

#include "compat.h"
#include "numeral.h"
#include "util.h"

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

/* Multiplies the number @p n by @p mul, from 2 to 16, and adds @p add, less
 * than @p mul. Returns true if the result does not fit in NUMERAL_BITS bits.
 */
static bool
numeral_mul_add (uint64_t *n,
                 unsigned  mul,
                 unsigned  add)
{
	uint64_t carry = add;
	for (unsigned limb = 0; limb < NUMERAL_LIMBS; ++limb) {
		uint64_t const low = (n[limb] & UINT32_MAX) * mul + carry;
		uint64_t const high = (n[limb] >> 32) * mul + (low >> 32);
		n[limb] = high << 32 | (low & UINT32_MAX);
		carry = high >> 32;
	}
	return carry;
}

int
numeral_read (uint64_t        *n,
              struct cstr_view text,
              unsigned         base,
              unsigned         bits)
{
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
	/* Every digit is checked, also after the number is too large. */
	bool over = false;
	for (size_t i = 0; i < text.len; ++i) {
		unsigned const digit = util_hex_digit((unsigned char)text.data[i]);
		if (digit >= base) {
			memset(n, 0, NUMERAL_LIMBS * sizeof *n);
			return EINVAL;
		}
		over = over || numeral_mul_add(n, base, digit);
	}
	if (over) {
		memset(n, 0, NUMERAL_LIMBS * sizeof *n);
		return negative && !bits ? EDOM : ERANGE;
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
	/* The number in 32-bit words, the lowest first. Each pass divides it
	 * by 10^9 and writes the remainder as the next 9 digits from the
	 * end, until the quotient is 0. */
	uint32_t words[2 * NUMERAL_LIMBS];
	for (unsigned k = 0; k < NUMERAL_LIMBS; ++k) {
		words[2 * k] = (uint32_t)n[k];
		words[2 * k + 1] = (uint32_t)(n[k] >> 32);
	}
	char digits[sizeof ((struct numeral_text *)nullptr)->text];
	char *at = digits + sizeof digits;
	for (unsigned top = 2 * NUMERAL_LIMBS; ; ) {
		uint64_t rem = 0;
		for (unsigned k = top; k--; ) {
			rem = rem << 32 | words[k];
			words[k] = (uint32_t)(rem / 1000000000U);
			rem %= 1000000000U;
		}
		while (top && !words[top - 1])
			--top;
		for (unsigned i = 0; i < 9U && (top || rem || i == 0); ++i, rem /= 10U)
			*--at = (char)('0' + rem % 10U);
		if (!top)
			break;
	}
	struct numeral_text ret = {};
	memcpy(ret.text, at, (size_t)(digits + sizeof digits - at));
	return ret;
}
