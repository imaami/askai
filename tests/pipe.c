/** @file Unit tests of the pipes of records, src/pipe.c: records in and
 *  out of a pipe with compaction and growth, the end of a pipe, records
 *  as lines of text, lines as records, and fields as numbers.
 */
#include <errno.h>
#include <stdint.h>
#include <string.h>

#include "../src/dstr.h"
#include "../src/pipe.h"
#include "check.h"

/* The text of the record of the @p n fields at @p fields. */
static bool
printed (struct pipe_field const *fields,
         size_t                   n,
         char const              *want)
{
	struct dstr out = DSTR_INIT;
	bool const ok = !pipe_print(fields, n, &out) && !strcmp(dstr_get(&out), want);
	dstr_cleanup(&out);
	return ok;
}

/* Stores in the @p len limbs at @p n the number @p base to the power @p k,
 * for a base up to 2^31.
 */
static void
power_of (uint64_t *n,
          size_t    len,
          unsigned  base,
          unsigned  k)
{
	memset(n, 0, len * sizeof *n);
	n[0] = 1;
	while (k--) {
		uint64_t carry = 0;
		for (size_t i = 0; i < len; ++i) {
			uint64_t const low = (n[i] & UINT32_MAX) * base + carry;
			uint64_t const high = (n[i] >> 32) * base + (low >> 32);
			n[i] = (low & UINT32_MAX) | high << 32;
			carry = high >> 32;
		}
	}
}

static void
check_records (void)
{
	struct pipe p = {};
	struct pipe_field got[4];
	size_t n = 1;
	CHECK(pipe_take(&p, got, 4, &n) == EAGAIN && n == 0);
	/* A record of a number and a text, read where it lies. */
	uint64_t const big[] = { 1, 2, 3, 4 };
	struct pipe_field const row[] = {
		pipe_number(big, 4, 16 | PIPE_PREFIX, 256, ' '),
		pipe_text(CSTR_VIEW("0.1.100"), 0),
	};
	CHECK(!pipe_append(&p, row, 2));
	CHECK(!pipe_take(&p, got, 4, &n) && n == 2);
	CHECK(got[0].base == (16 | PIPE_PREFIX) && got[0].len == 4 && got[0].width == 256 &&
	      got[0].sep == ' ' && !memcmp(got[0].limbs, big, sizeof big));
	CHECK(!got[1].base && got[1].len == 7 && !memcmp(got[1].text, "0.1.100", 7));
	CHECK(pipe_take(&p, got, 4, &n) == EAGAIN);
	/* A reader gets at most max fields, the last with no separator. */
	CHECK(!pipe_append(&p, row, 2));
	CHECK(!pipe_take(&p, got, 1, &n) && n == 1 && got[0].sep == 0);
	/* Many records: the words that are read make room, and the buffer
	 * grows, past PIPE_LIMIT. */
	for (uint64_t k = 0; k < 20000; ++k) {
		struct pipe_field const one = pipe_number(&k, 1, 10, 0, 0);
		CHECK(!pipe_append(&p, &one, 1));
		if (k % 3 == 2) {
			CHECK(!pipe_take(&p, got, 4, &n) && n == 1 &&
			      got[0].limbs[0] == (k - 2) / 3);
		}
	}
	CHECK(pipe_full(&p));
	uint64_t last = 0;
	size_t count = 0;
	while (!pipe_take(&p, got, 4, &n)) {
		CHECK(n == 1 && (count == 0 || got[0].limbs[0] == last + 1));
		last = got[0].limbs[0];
		++count;
	}
	CHECK(last == 19999 && !pipe_full(&p));
	p.ended = 1;
	CHECK(pipe_take(&p, got, 4, &n) == ENODATA);
	/* Refused fields leave the pipe as it was. */
	p.ended = 0;
	struct pipe_field bad = pipe_number(big, 1, 10, 0, ',');
	CHECK(pipe_append(&p, &bad, 1) == EINVAL);
	/* A base from 2 to 36, a prefix only in the bases 2, 8 and 16, and a
	 * width only in a base that is a power of two. */
	static uint16_t const bases[] = {
		1, NUMERAL_BASE_MAX + 1, 10 | PIPE_PREFIX, 3 | PIPE_PREFIX, PIPE_PREFIX,
	};
	for (size_t i = 0; i < sizeof bases / sizeof *bases; ++i) {
		bad = pipe_number(big, 1, bases[i], 0, 0);
		CHECK(pipe_append(&p, &bad, 1) == EINVAL);
	}
	bad = pipe_number(big, 1, 10, 8, 0);
	CHECK(pipe_append(&p, &bad, 1) == EINVAL && pipe_append(&p, row, 0) == EINVAL);
	CHECK(pipe_take(&p, got, 4, &n) == EAGAIN);
	pipe_fini(&p);
	/* A pipe holds PIPE_MAX words at most. */
	static char text[1 << 20];
	struct pipe_field const huge = pipe_text(cstr_view_n(text, sizeof text), 0);
	int e = 0;
	size_t written = 0;
	while (!(e = pipe_append(&p, &huge, 1)))
		++written;
	CHECK(e == EFBIG && written == 15);
	pipe_fini(&p);
}

/* Records moved from one pipe to another: by a swap of the buffers into an
 * empty pipe, and by a copy behind the records of a pipe that holds some;
 * each pipe keeps its end.
 */
static void
check_move (void)
{
	struct pipe a = {};
	struct pipe b = { .ended = 1 };
	CHECK(!pipe_move(&b, &a) && b.head == b.tail && b.ended);
	for (uint64_t k = 1; k <= 3; ++k) {
		struct pipe_field const f = pipe_number(&k, 1, 10, 0, 0);
		CHECK(!pipe_append(&a, &f, 1));
		uint64_t const *const words = a.words;
		bool const swap = b.head == b.tail;
		CHECK(!pipe_move(&b, &a) && a.head == a.tail && !a.ended && b.ended);
		CHECK(swap == (b.words == words));
	}
	struct pipe_field got;
	size_t n = 0;
	for (uint64_t want = 1; want <= 3; ++want)
		CHECK(!pipe_take(&b, &got, 1, &n) && n == 1 && got.limbs[0] == want);
	CHECK(pipe_take(&b, &got, 1, &n) == ENODATA);
	pipe_fini(&a);
	pipe_fini(&b);
}

static void
check_text (void)
{
	/* 2^120 in decimal, numbers at a width, and separators. */
	uint64_t const r120[] = { 0, UINT64_C(1) << 56 };
	uint64_t const seq[] = { 0x09af };
	uint64_t const zero[] = { 0 };
	uint64_t const masks[] = { 0, 1, 100, 10548 };
	struct pipe_field const row[] = {
		pipe_number(seq, 1, 16 | PIPE_PREFIX, 16, ' '),
		pipe_number(&masks[0], 1, 10, 0, '.'),
		pipe_number(&masks[1], 1, 10, 0, '.'),
		pipe_number(&masks[2], 1, 10, 0, '.'),
		pipe_number(&masks[3], 1, 10, 0, 0),
	};
	CHECK(printed(row, 5, "0x09af 0.1.100.10548\n"));
	struct pipe_field const r[] = { pipe_number(r120, 2, 10, 0, 0) };
	CHECK(printed(r, 1, "1329227995784915872903807060280344576\n"));
	struct pipe_field const mixed[] = {
		pipe_number(seq, 1, 16, 32, '\t'),
		pipe_number(seq, 1, 2 | PIPE_PREFIX, 16, '\t'),
		pipe_number(zero, 1, 10, 0, '\t'),
		pipe_number(zero, 0, 16 | PIPE_PREFIX, 0, '\t'),
		pipe_text(CSTR_VIEW("steps"), 0),
	};
	CHECK(printed(mixed, 5, "000009af\t0b0000100110101111\t0\t0x0\tsteps\n"));
	/* 27 in the bases 3, 8 after 0, 8 at a width of 12 bits, 4, 32 at a
	 * width of 10 bits, and 36. */
	uint64_t const n27[] = { 27 };
	struct pipe_field const bases[] = {
		pipe_number(n27, 1, 3, 0, ' '),
		pipe_number(n27, 1, 8 | PIPE_PREFIX, 0, ' '),
		pipe_number(n27, 1, 8, 12, ' '),
		pipe_number(n27, 1, 4, 0, ' '),
		pipe_number(n27, 1, 32, 10, ' '),
		pipe_number(n27, 1, NUMERAL_BASE_MAX, 0, 0),
	};
	CHECK(printed(bases, 6, "1000 033 0033 123 0r r\n"));
	/* 3^200 in the base 3 and 36^60 in the base 36, numbers of five limbs,
	 * are 1 and zeros. */
	static struct { unsigned base, k; } const powers[] = { { 3, 200 }, { 36, 60 } };
	for (size_t i = 0; i < sizeof powers / sizeof *powers; ++i) {
		uint64_t power[8];
		power_of(power, 8, powers[i].base, powers[i].k);
		char want[256] = "1";
		memset(want + 1, '0', powers[i].k);
		want[powers[i].k + 1] = '\n';
		struct pipe_field const f = pipe_number(power, 8, (uint16_t)powers[i].base, 0, 0);
		CHECK(printed(&f, 1, want));
	}
	/* A line splits at spaces and tabs, without a carriage return. */
	struct pipe_field fields[8];
	size_t const n = pipe_split(CSTR_VIEW("  0x021d  0.1.100\t7\r"), fields, 8);
	CHECK(n == 3 && fields[0].len == 6 && !memcmp(fields[0].text, "0x021d", 6) &&
	      fields[0].sep == ' ' && fields[1].sep == '\t' && fields[2].sep == 0 &&
	      fields[2].len == 1 && fields[2].text[0] == '7');
	/* A field as a number: a text field is read, a number field is as
	 * it is. */
	uint64_t number[4];
	size_t len = 9;
	CHECK(!pipe_field_number(&fields[0], number, 4, &len, 0) && number[0] == 0x21d &&
	      len == 1);
	CHECK(pipe_split(CSTR_VIEW(" \t\r"), fields, 8) == 0);
	CHECK(pipe_split(CSTR_VIEW("a b c"), fields, 2) == 2 && fields[1].sep == 0);
	CHECK(!pipe_field_number(&row[0], number, 4, &len, 0) && number[0] == 0x09af &&
	      !number[1] && len == 1);
	/* An octal digit lies across two limbs at the bit 63. */
	struct pipe_field const ones = pipe_text(CSTR_VIEW("01777777777777777777777"), 0);
	CHECK(!pipe_field_number(&ones, number, 4, &len, 0) && number[0] == UINT64_MAX &&
	      !number[1] && len == 1);
	struct pipe_field const six = pipe_text(CSTR_VIEW("06000000000000000000000"), 0);
	CHECK(!pipe_field_number(&six, number, 4, &len, 0) && !number[0] && number[1] == 3 &&
	      len == 2);
	CHECK(pipe_field_number(&six, number, 1, &len, 0) == ERANGE && !len);
	struct pipe_field const neg = pipe_text(CSTR_VIEW("-1"), 0);
	CHECK(pipe_field_number(&neg, number, 4, &len, 0) == EDOM && !len);
	/* A minus sign before 0 is refused without bits too, and is 0 with. */
	struct pipe_field const minus = pipe_text(CSTR_VIEW("-0"), 0);
	CHECK(pipe_field_number(&minus, number, 4, &len, 0) == EDOM && !len);
	CHECK(!pipe_field_number(&minus, number, 4, &len, 8) && !len && !number[0]);
	CHECK(!pipe_field_number(&neg, number, 4, &len, 8) && number[0] == 0xff && len == 1);
	struct pipe_field const wide = pipe_number(masks, 4, 10, 0, 0);
	CHECK(!pipe_field_number(&wide, number, 4, &len, 0) && number[3] == 10548 && len == 4);
	CHECK(pipe_field_number(&wide, number, 3, &len, 0) == ERANGE && !len);
}

/* A number of 2^20 bits through a pipe, printed in each base and read
 * back from its text.
 */
static void
check_huge (void)
{
	enum { LIMBS = (1 << 20) / 64 };
	static uint64_t number[LIMBS];
	static uint64_t back[LIMBS + 1];
	uint64_t state = 7;
	for (size_t k = 0; k < LIMBS; ++k)
		number[k] = state = state * UINT64_C(6364136223846793005) + 1442695040888963407;
	number[LIMBS - 1] |= UINT64_C(1) << 63;
	struct pipe p = {};
	struct pipe_field const in = pipe_number(number, LIMBS, 10, 0, 0);
	CHECK(!pipe_append(&p, &in, 1) && pipe_full(&p));
	struct pipe_field got;
	size_t n = 0;
	CHECK(!pipe_take(&p, &got, 1, &n) && n == 1 && got.len == LIMBS && got.limbs != number &&
	      !memcmp(got.limbs, number, sizeof number));
	static uint16_t const bases[] = { 10, 16 | PIPE_PREFIX, 2 | PIPE_PREFIX };
	static size_t const lengths[] = { 315653 + 1, 262147, 1048579 };
	for (size_t i = 0; i < sizeof bases / sizeof *bases; ++i) {
		struct pipe_field const f = pipe_number(got.limbs, got.len, bases[i], 0, 0);
		struct dstr out = DSTR_INIT;
		CHECK(!pipe_print(&f, 1, &out));
		size_t const chars = dstr_len(&out);
		CHECK(chars == lengths[i]);
		struct pipe_field const text = pipe_text(cstr_view_n(dstr_get(&out), chars - 1), 0);
		size_t len = 0;
		CHECK(!pipe_field_number(&text, back, LIMBS + 1, &len, 0) && len == LIMBS &&
		      !memcmp(back, number, sizeof number));
		CHECK(pipe_field_number(&text, back, LIMBS - 1, &len, 0) == ERANGE);
		dstr_cleanup(&out);
	}
	/* The number read back from its octal digits, after a 0, which lie
	 * across two limbs at every 64th digit from the lowest. */
	enum { DIGITS = ((1 << 20) + 2) / 3 };
	static char octal[DIGITS + 1];
	octal[0] = '0';
	for (size_t d = 0; d < DIGITS; ++d) {
		size_t const at = 3 * d;
		uint64_t value = number[at / 64] >> at % 64;
		if (at % 64 > 61 && at / 64 + 1 < LIMBS)
			value |= number[at / 64 + 1] << (64 - at % 64);
		octal[DIGITS - d] = (char)('0' + (value & 7));
	}
	struct pipe_field const oct = pipe_text(cstr_view_n(octal, sizeof octal), 0);
	size_t len = 0;
	CHECK(!pipe_field_number(&oct, back, LIMBS + 1, &len, 0) && len == LIMBS &&
	      !memcmp(back, number, sizeof number));
	/* The number printed in the base 8 after a 0 is those digits. */
	struct pipe_field const in8 = pipe_number(number, LIMBS, 8 | PIPE_PREFIX, 0, 0);
	struct dstr out = DSTR_INIT;
	CHECK(!pipe_print(&in8, 1, &out) && dstr_len(&out) == sizeof octal + 1 &&
	      !memcmp(dstr_get(&out), octal, sizeof octal));
	dstr_cleanup(&out);
	pipe_fini(&p);
}

int
main (void)
{
	check_records();
	check_move();
	check_text();
	check_huge();
	return check_report("pipe");
}
