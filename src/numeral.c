/** @file numeral.c
 *
 * The text of whole numbers of any size (numeral.h). The digits of the
 * bases 2, 8 and 16 are bits, which go straight from the text to the limbs,
 * and the digits of the bases 2, 4 and 16 straight from the limbs to the
 * text. The other digits go through libgmp: mpn_set_str() reads decimal
 * digits, and mpn_get_str() writes those of the other bases. They convert
 * the values of the digits, a byte each, to and from limbs, which
 * are the uint64_t limbs of numeral.h. The digit values, and the limbs that
 * libgmp writes or destroys, are on the stack for a number of up to
 * NUMERAL_SMALL digits. A longer number has them in memory of its own for
 * the conversion, as libgmp allocates memory of its own to convert a
 * number of thousands of digits too.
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

static_assert(GMP_NAIL_BITS == 0 && GMP_NUMB_BITS == 64
              && _Generic((mp_limb_t)0, uint64_t: true, default: false),
              "the limbs of libgmp are the uint64_t limbs of numeral.h");

enum {
	/* decimal digits whose values are on the stack, at most */
	NUMERAL_SMALL       = 1024,
	/* limbs of a number of NUMERAL_SMALL decimal digits and a limb more,
	 * as 19 decimal digits are less than 2^64 */
	NUMERAL_SMALL_LIMBS = NUMERAL_SMALL / 19 + 2,
	/* digits of the base 3 for a limb, the most of any base from 3 on */
	NUMERAL_BASE3_LIMB  = 41,
};

/* The digit of each value, for every base up to NUMERAL_BASE_MAX. */
static char const numeral_digit[] = "0123456789abcdefghijklmnopqrstuvwxyz";
static_assert(sizeof numeral_digit == NUMERAL_BASE_MAX + 1, "a digit for each value");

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

/* Reads the @p count digits of the base 2^@p shift at @p text, which are
 * digits of the base and the first of which is not 0, into the @p max
 * limbs at @p n, which are 0, and stores the limbs of the number in
 * @p *len. Returns 0, or ERANGE for a number of more than @p max limbs.
 */
static int
numeral_bits (uint64_t   *n,
              size_t      max,
              size_t     *len,
              char const *text,
              size_t      count,
              unsigned    shift)
{
	size_t const bits = (count - 1) * shift
	                  + stdc_bit_width(util_hex_digit((unsigned char)*text));
	if (bits > 64 * max)
		return ERANGE;
	/* From the last digit, which is the lowest bits, up: limb gathers the
	 * fill bits of the next limb. The bits of a digit over a full limb,
	 * which an octal digit can have, start the limb after it. The digits
	 * are checked: a digit 0 to 9 is its low 4 bits, and a letter a to f
	 * of either case is 9 more than its low 4 bits. */
	uint64_t limb = 0;
	unsigned fill = 0;
	size_t at = 0;
	for (size_t i = count; i--; ) {
		unsigned char const c = (unsigned char)text[i];
		uint64_t const digit = (c & 15U) + 9U * (c >> 6);
		limb |= digit << fill;
		fill += shift;
		if (fill < 64)
			continue;
		n[at++] = limb;
		fill -= 64;
		limb = digit >> (shift - fill);
	}
	if (limb)
		n[at++] = limb;
	*len = at;
	return 0;
}

/* Converts the @p count decimal digits at @p text, the first of which is
 * not 0, into the @p max limbs at @p n, which are 0, and stores the limbs
 * of the number in @p *len. Returns 0, ERANGE for a number of more than
 * @p max limbs, or ENOMEM.
 */
static int
numeral_decimal (uint64_t   *n,
                 size_t      max,
                 size_t     *len,
                 char const *text,
                 size_t      count)
{
	/* Each digit after the first is more than 3 bits, so libgmp does not
	 * convert a text that is too long for max limbs. */
	if ((count - 1) * 3 >= 64 * max)
		return ERANGE;
	/* mpn_set_str() reads the value of each digit, and writes into room
	 * for the largest number of count digits and a limb more. */
	struct {
		uint64_t      limbs[NUMERAL_SMALL_LIMBS];
		unsigned char digits[NUMERAL_SMALL];
	} small;
	bool const big = count > sizeof small.digits;
	unsigned char *const digits = big ? malloc(count) : small.digits;
	uint64_t *const limbs = big ? malloc((count / 19 + 2) * sizeof *limbs) : small.limbs;
	int e = digits && limbs ? 0 : ENOMEM;
	if (!e) {
		for (size_t i = 0; i < count; ++i)
			digits[i] = (unsigned char)(text[i] - '0');
		size_t const used = (size_t)mpn_set_str(limbs, digits, count, 10);
		e = used > max ? ERANGE : 0;
		if (!e) {
			memcpy(n, limbs, used * sizeof *n);
			*len = used;
		}
	}
	if (big) {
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
	 * no digits of the number. */
	size_t zeros = 0;
	for (size_t i = 0; i < text.len; ++i) {
		unsigned const digit = util_hex_digit((unsigned char)text.data[i]);
		if (digit >= base)
			return EINVAL;
		zeros += zeros == i && !digit;
	}
	/* Without bits, a minus sign is refused, also before 0. */
	if (negative && !bits)
		return EDOM;
	char const *const digits = text.data + zeros;
	size_t const count = text.len - zeros;
	int e = !count ? 0
	      : base == 10 ? numeral_decimal(n, max, len, digits, count)
	      : numeral_bits(n, max, len, digits, count, stdc_trailing_zeros(base));
	if (e || !negative || !*len)
		return e;
	size_t const words = (bits + 63) / 64;
	e = words > max ? ERANGE : 0;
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

/* Appends @p count zeros to @p out. Returns 0 or ENOMEM. */
static int
numeral_zeros (struct dstr *out,
               size_t       count)
{
	static char const zeros[] = "0000000000000000000000000000000000000000000000000000000000000000";
	for (size_t part; count; count -= part) {
		part = count < sizeof zeros - 1 ? count : sizeof zeros - 1;
		if (!dstr_cat_n(out, zeros, part))
			return ENOMEM;
	}
	return 0;
}

/* Writes at @p text the @p count digits of the base 2^@p shift, 2, 4 or 16,
 * of the number of @p len limbs at @p n, from its digit @p top down: the
 * digit top first. The digits go in from the lowest of the run up, a limb
 * at a time.
 */
static void
numeral_bits_run (uint64_t const *n,
                  size_t          len,
                  unsigned        shift,
                  size_t          top,
                  size_t          count,
                  char           *text)
{
	unsigned const per = 64 / shift;  /* digits of a limb */
	unsigned const mask = (1U << shift) - 1U;
	size_t digit = top + 1 - count;
	for (size_t i = count; i; ) {
		unsigned const below = digit % per;
		size_t const take = per - below < i ? per - below : i;
		uint64_t limb = digit / per < len ? n[digit / per] >> below * shift : 0;
		for (size_t k = take; k--; limb >>= shift)
			text[--i] = numeral_digit[limb & mask];
		digit += take;
	}
}

/* Appends to @p out the digits of the base 2^@p shift, 2, 4 or 16, of the
 * number of @p len limbs at @p n, without zero limbs above them, with zeros
 * before the digits up to @p digits digits. The digits go out from the
 * highest, in runs of a buffer on the stack. Returns 0 or ENOMEM.
 */
static int
numeral_bits_print (uint64_t const *n,
                    size_t          len,
                    unsigned        shift,
                    size_t          digits,
                    struct dstr    *out)
{
	size_t const needed = (numeral_width(n, len) + shift - 1) / shift;
	char piece[256];
	for (size_t left = needed > digits ? needed : digits; left; ) {
		size_t const run = left < sizeof piece ? left : sizeof piece;
		numeral_bits_run(n, len, shift, left - 1, run, piece);
		if (!dstr_cat_n(out, piece, run))
			return ENOMEM;
		left -= run;
	}
	return 0;
}

/* Appends to @p out the digits of the base @p base, from 3 to
 * NUMERAL_BASE_MAX, of the number of @p len limbs at @p n, one limb or
 * more without zero limbs above them, with zeros before the digits up to
 * @p digits digits. Returns 0 or ENOMEM.
 */
static int
numeral_radix_print (uint64_t const *n,
                     size_t          len,
                     unsigned        base,
                     size_t          digits,
                     struct dstr    *out)
{
	/* A decimal number of one limb needs no libgmp. */
	if (len == 1 && base == 10) {
		char text[UTIL_DECIMAL];
		struct cstr_view const v = util_decimal(text + sizeof text, n[0], 0);
		int const e = numeral_zeros(out, v.len < digits ? digits - v.len : 0);
		return e ? e : dstr_cat_n(out, v.data, v.len) ? 0 : ENOMEM;
	}
	/* mpn_get_str() destroys the limbs that it reads, unless the base is
	 * a power of two, and writes the value of each digit, the highest
	 * first, with zeros before them, into room for the digits of the
	 * largest number of len limbs and a byte more. */
	struct {
		uint64_t      limbs[NUMERAL_SMALL_LIMBS];
		unsigned char digits[NUMERAL_SMALL_LIMBS * NUMERAL_BASE3_LIMB + 1];
	} small;
	bool const big = len > array_size(small.limbs);
	uint64_t *const limbs = big ? malloc(len * sizeof *limbs) : small.limbs;
	unsigned char *const text = big ? malloc(len * NUMERAL_BASE3_LIMB + 1) : small.digits;
	int e = limbs && text ? 0 : ENOMEM;
	if (!e) {
		memcpy(limbs, n, len * sizeof *limbs);
		size_t const count = mpn_get_str(text, (int)base, limbs, (mp_size_t)len);
		size_t skip = 0;
		while (skip < count && !text[skip])
			++skip;
		for (size_t i = skip; i < count; ++i)
			text[i] = (unsigned char)numeral_digit[text[i]];
		size_t const kept = count - skip;
		e = numeral_zeros(out, kept < digits ? digits - kept : 0);
		if (!e && !dstr_cat_n(out, (char const *)text + skip, kept))
			e = ENOMEM;
	}
	if (big) {
		free(limbs);
		free(text);
	}
	return e;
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
	if (!len)
		return numeral_zeros(out, digits);
	/* The digits of a base 2^k whose k divides 64 lie within the limbs. */
	unsigned const shift = stdc_trailing_zeros(base);
	return base == 1U << shift && 64 % shift == 0
	       ? numeral_bits_print(n, len, shift, digits, out)
	       : numeral_radix_print(n, len, base, digits, out);
}
