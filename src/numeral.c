/** @file numeral.c
 *
 * The text of whole numbers of any size (numeral.h). libgmp converts the
 * digits of a number with mpn_set_str() and mpn_get_str(), which work on
 * limbs of its own. A limb of libgmp is 64 bits or a part of 64 bits, so a
 * number in 64-bit limbs converts to and from them limb by limb.
 */
#include <ctype.h>
#include <errno.h>
#include <gmp.h>
#include <stdbit.h>
#include <stdlib.h>
#include <string.h>

#include "compat.h"
#include "dstr.h"
#include "numeral.h"
#include "util.h"

static_assert(GMP_NAIL_BITS == 0 && 64 % GMP_NUMB_BITS == 0, "the limbs of libgmp");

/* The limbs of libgmp in a limb of 64 bits. */
enum { NUMERAL_PER = 64 / GMP_NUMB_BITS };

size_t
numeral_width (uint64_t const *n,
               size_t          len)
{
	while (len && !n[len - 1])
		--len;
	return len ? 64 * (len - 1) + stdc_bit_width(n[len - 1]) : 0;
}

void
numeral_ones (uint64_t *n,
              size_t    len,
              size_t    bits)
{
	for (size_t limb = 0; limb < len; ++limb) {
		size_t const part = bits < 64 ? bits : 64;
		n[limb] = part ? UINT64_MAX >> (64 - part) : 0;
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

/* Converts the @p count digits of the base @p base at @p text, which are
 * digits of the base and the first of which is not 0, into the @p max
 * limbs at @p n, which are 0, and stores the limbs of the number in @p *len.
 * Returns 0, ERANGE for a number of more than @p max limbs, or ENOMEM.
 */
static int
numeral_convert (uint64_t   *n,
                 size_t      max,
                 size_t     *len,
                 char const *text,
                 size_t      count,
                 unsigned    base)
{
	/* A digit is 4 bits at most, and mpn_set_str() needs one limb more
	 * than the number. A number of up to 128 digits needs no memory of
	 * its own. */
	unsigned char few[128];
	mp_limb_t limbs_few[sizeof few * 4 / GMP_NUMB_BITS + 2];
	bool const many = count > sizeof few;
	unsigned char *const digits = many ? malloc(count) : few;
	mp_limb_t *const limbs = many ? malloc((count * 4 / GMP_NUMB_BITS + 2) * sizeof *limbs)
	                              : limbs_few;
	int e = !digits || !limbs ? ENOMEM : 0;
	if (!e) {
		for (size_t i = 0; i < count; ++i)
			digits[i] = (unsigned char)util_hex_digit((unsigned char)text[i]);
		size_t const used = (size_t)mpn_set_str(limbs, digits, count, (int)base);
		size_t const words = (used + NUMERAL_PER - 1) / NUMERAL_PER;
		e = words > max ? ERANGE : 0;
		for (size_t k = 0; !e && k < used; ++k)
			n[k / NUMERAL_PER] |= (uint64_t)limbs[k] << (k % NUMERAL_PER * GMP_NUMB_BITS);
		*len = e ? 0 : words;
	}
	if (many) {
		free(digits);
		free(limbs);
	}
	return e;
}

int
numeral_read (uint64_t        *n,
              size_t           max,
              size_t          *len,
              struct cstr_view text,
              unsigned         base,
              size_t           bits)
{
	*len = 0;
	memset(n, 0, max * sizeof *n);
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
	/* Every digit is checked. The zeros before the first other digit are
	 * no digits of the number for libgmp. */
	size_t zeros = 0;
	for (size_t i = 0; i < text.len; ++i) {
		unsigned const digit = util_hex_digit((unsigned char)text.data[i]);
		if (digit >= base)
			return EINVAL;
		zeros += zeros == i && !digit;
	}
	int e = zeros < text.len
	      ? numeral_convert(n, max, len, text.data + zeros, text.len - zeros, base) : 0;
	if (e)
		return e == ERANGE && negative && !bits ? EDOM : e;
	if (!negative || !*len)
		return 0;
	size_t const words = (bits + 63) / 64;
	e = !bits ? EDOM : words > max ? ERANGE : 0;
	if (!e) {
		/* 2^bits minus the number is the number minus 1 with its bits
		 * inverted, if the number minus 1 is under 2^(bits-1). */
		for (size_t limb = 0; !n[limb]--; ++limb)
			;
		e = numeral_width(n, *len) >= bits ? EOVERFLOW : 0;
	}
	if (e) {
		memset(n, 0, max * sizeof *n);
		*len = 0;
		return e;
	}
	for (size_t limb = 0; limb < words; ++limb)
		n[limb] = ~n[limb];
	if (bits % 64)
		n[words - 1] &= UINT64_MAX >> (64 - bits % 64);
	*len = words;
	while (*len && !n[*len - 1])
		--*len;
	return 0;
}

int
numeral_print (uint64_t const *n,
               size_t          len,
               unsigned        base,
               size_t          digits,
               struct dstr    *out)
{
	while (len && !n[len - 1])
		--len;
	if (!digits)
		digits = 1;
	if (base != 10) {
		/* From the last digit back, 64 / shift digits of each limb. */
		unsigned const shift = base == 2 ? 1 : 4;
		size_t const needed = (numeral_width(n, len) + shift - 1) / shift;
		size_t const total = needed > digits ? needed : digits;
		char *const text = malloc(total);
		if (!text)
			return ENOMEM;
		char *at = text + total;
		for (size_t limb = 0; at > text; ++limb) {
			uint64_t value = limb < len ? n[limb] : 0;
			for (unsigned i = 0; i < 64U / shift && at > text; ++i, value >>= shift)
				*--at = "0123456789abcdef"[value & ((1U << shift) - 1U)];
		}
		bool const ok = dstr_cat_n(out, text, total);
		free(text);
		return ok ? 0 : ENOMEM;
	}
	/* mpn_get_str() writes digit values, the highest first, and can write
	 * zeros before them. It overwrites the limbs it reads, and needs one
	 * byte more than the digits. */
	size_t const used = len * NUMERAL_PER;
	mp_limb_t *const limbs = malloc((used ? used : 1) * sizeof *limbs);
	unsigned char *const text = malloc(len * 20 + digits + 2);
	int e = !limbs || !text ? ENOMEM : 0;
	size_t count = 0;
	if (!e && len) {
		for (size_t k = 0; k < used; ++k)
			limbs[k] = (mp_limb_t)(n[k / NUMERAL_PER] >> (k % NUMERAL_PER * GMP_NUMB_BITS));
		size_t top = used;
		while (top && !limbs[top - 1])
			--top;
		count = mpn_get_str(text, 10, limbs, (mp_size_t)top);
	}
	if (!e) {
		size_t zeros = 0;
		while (zeros < count && !text[zeros])
			++zeros;
		size_t const kept = count - zeros;
		size_t const pad = kept < digits ? digits - kept : 0;
		for (size_t i = 0; i < kept; ++i)
			text[i + pad] = (unsigned char)('0' + text[zeros + i]);
		memset(text, '0', pad);
		e = dstr_cat_n(out, (char const *)text, pad + kept) ? 0 : ENOMEM;
	}
	free(limbs);
	free(text);
	return e;
}

struct numeral_text
numeral_digits (uint64_t const *n,
                unsigned        shift,
                unsigned        digits)
{
	unsigned const most = NUMERAL_BITS / shift;
	unsigned const needed = (numeral_width(n, NUMERAL_LIMBS) + shift - 1U) / shift;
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
