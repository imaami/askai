/** @file pipe.c
 *
 * Pipes of records, and records as text (pipe.h). A record is words in
 * the buffer of its pipe: a header with the number of its fields and of
 * its words, then for each field two header words, its length and width,
 * then its base and separator, and its limbs, or its bytes in whole words.
 */
#include <stdbit.h>
#include <stdlib.h>
#include <string.h>

#include "dstr.h"
#include "pipe.h"
#include "util.h"

/* The words of the payload of the field @p f. */
static size_t
pipe_payload (struct pipe_field const *f)
{
	return f->base ? f->len : ((size_t)f->len + 7) / 8;
}

/* Returns true if @p f is a field that a pipe takes: a text, or a number
 * in a base from 2 to NUMERAL_BASE_MAX, with a prefix only in a base that
 * has one, and a width only in a base that is a power of two.
 */
static bool
pipe_valid (struct pipe_field const *f)
{
	unsigned const base = (unsigned)f->base & ~(unsigned)PIPE_PREFIX;
	bool const sep = !f->sep || f->sep == ' ' || f->sep == '\t' || f->sep == '.';
	bool const number = base >= 2 && base <= NUMERAL_BASE_MAX &&
	                    (!(f->base & PIPE_PREFIX) || PIPE_PREFIXED >> base & 1) &&
	                    (!f->width || !(base & (base - 1)));
	return sep && (!f->base || number) && f->len <= UINT32_MAX;
}

/* Makes room for @p need words at the tail of @p p: the words that are
 * read make room first, and then the buffer grows. Returns 0, EFBIG if
 * @p p would hold more than PIPE_MAX words, or ENOMEM.
 */
static int
pipe_room (struct pipe *p,
           size_t       need)
{
	if (p->tail - p->head + need > PIPE_MAX)
		return EFBIG;
	if (p->tail + need > p->cap && p->head) {
		memmove(p->words, p->words + p->head, (p->tail - p->head) * sizeof *p->words);
		p->tail -= p->head;
		p->head = 0;
	}
	if (p->tail + need > p->cap) {
		size_t cap = p->cap ? 2 * p->cap : 1024;
		while (cap < p->tail + need)
			cap *= 2;
		uint64_t *const words = realloc(p->words, cap * sizeof *words);
		if (!words)
			return ENOMEM;
		p->words = words;
		p->cap = cap;
	}
	return 0;
}

int
pipe_append (struct pipe             *p,
             struct pipe_field const *fields,
             size_t                   n)
{
	if (!n || n > UINT16_MAX)
		return EINVAL;
	size_t need = 1 + 2 * n;
	for (size_t i = 0; i < n; ++i) {
		if (!pipe_valid(&fields[i]))
			return EINVAL;
		need += pipe_payload(&fields[i]);
	}
	int const e = pipe_room(p, need);
	if (e)
		return e;
	uint64_t *at = p->words + p->tail;
	*at++ = need | (uint64_t)n << 32;
	for (size_t i = 0; i < n; ++i) {
		struct pipe_field const *const f = &fields[i];
		*at++ = f->len | (uint64_t)f->width << 32;
		*at++ = f->base | (uint64_t)f->sep << 16;
		size_t const words = pipe_payload(f);
		if (words) {
			/* The last word of a text is zero beyond its bytes. */
			at[words - 1] = 0;
			memcpy(at, f->base ? (void const *)f->limbs : f->text,
			       f->base ? words * sizeof *at : f->len);
		}
		at += words;
	}
	p->tail += need;
	return 0;
}

int
pipe_take (struct pipe       *p,
           struct pipe_field *fields,
           size_t             max,
           size_t            *n)
{
	*n = 0;
	if (p->head == p->tail)
		return p->ended ? ENODATA : EAGAIN;
	uint64_t const *at = p->words + p->head;
	uint64_t const head = *at++;
	size_t const count = head >> 32 & UINT16_MAX;
	for (size_t i = 0; i < count && i < max; ++i) {
		uint64_t const size = *at++;
		uint64_t const how = *at++;
		struct pipe_field *const f = &fields[i];
		*f = (struct pipe_field){
			.len   = (uint32_t)size,
			.width = (uint32_t)(size >> 32),
			.base  = (uint16_t)how,
			.sep   = (uint16_t)(how >> 16),
		};
		if (f->base)
			f->limbs = at;
		else
			f->text = (char const *)at;
		at += pipe_payload(f);
		++*n;
	}
	/* The separator after the last field that the reader gets. */
	if (*n)
		fields[*n - 1].sep = 0;
	p->head += (uint32_t)head;
	if (p->head == p->tail)
		p->head = p->tail = 0;
	return 0;
}

int
pipe_move (struct pipe *dst,
           struct pipe *src)
{
	size_t const words = src->tail - src->head;
	if (!words)
		return 0;
	/* An empty pipe takes the buffer of the other, which takes its own
	 * for reuse; each keeps its end. */
	if (dst->head == dst->tail) {
		struct pipe const was = *dst;
		*dst = (struct pipe){
			.words = src->words, .cap = src->cap, .head = src->head, .tail = src->tail,
			.ended = was.ended,
		};
		*src = (struct pipe){ .words = was.words, .cap = was.cap, .ended = src->ended };
		return 0;
	}
	int const e = pipe_room(dst, words);
	if (e)
		return e;
	memcpy(dst->words + dst->tail, src->words + src->head, words * sizeof *src->words);
	dst->tail += words;
	src->head = src->tail = 0;
	return 0;
}

void
pipe_fini (struct pipe *p)
{
	free(p->words);
	*p = (struct pipe){};
}

size_t
pipe_split (struct cstr_view   line,
            struct pipe_field *fields,
            size_t             max)
{
	size_t n = 0;
	size_t i = 0;
	while (n < max) {
		while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t' ||
		                        line.data[i] == '\r'))
			++i;
		if (i == line.len)
			break;
		size_t const start = i;
		while (i < line.len && line.data[i] != ' ' && line.data[i] != '\t' &&
		       line.data[i] != '\r')
			++i;
		char const sep = i < line.len && line.data[i] != '\r' ? line.data[i] : 0;
		fields[n++] = pipe_text(cstr_view_n(line.data + start, i - start), (uint8_t)sep);
	}
	if (n)
		fields[n - 1].sep = 0;
	return n;
}

/* Appends the number of the field @p f to @p out in its base, after its
 * prefix if it has one, with the digits of its width at least. Returns 0
 * or ENOMEM.
 */
static int
pipe_print_number (struct pipe_field const *f,
                   struct dstr             *out)
{
	static char const *const prefix[] = { [2] = "0b", [8] = "0", [16] = "0x" };
	unsigned const base = (unsigned)f->base & ~(unsigned)PIPE_PREFIX;
	if ((f->base & PIPE_PREFIX) && !dstr_cat(out, prefix[base]))
		return ENOMEM;
	/* A field with a width has a base 2^shift (pipe_valid()). */
	unsigned const shift = stdc_trailing_zeros(base);
	size_t const digits = f->width ? ((size_t)f->width + shift - 1) / shift : 0;
	return numeral_print(f->limbs, f->len, base, digits, out);
}

int
pipe_print (struct pipe_field const *fields,
            size_t                   n,
            struct dstr             *out)
{
	/* The fields go into line, which goes into out when the record ends:
	 * a record of short fields is one append. A field that does not fit,
	 * or a number of more than one limb or in a base other than 10, goes
	 * into out after what line holds. line keeps a byte for each separator. */
	char line[256];
	size_t fill = 0;
	for (size_t i = 0; i < n; ++i) {
		struct pipe_field const *const f = &fields[i];
		if (!pipe_valid(f))
			return EINVAL;
		size_t const room = sizeof line - 1 - fill;
		if (f->base == 10 && f->len <= 1 && room >= UTIL_DECIMAL) {
			char digits[UTIL_DECIMAL];
			struct cstr_view const v =
				util_decimal(digits + sizeof digits, f->len ? f->limbs[0] : 0, 0);
			memcpy(line + fill, v.data, v.len);
			fill += v.len;
		} else if (!f->base && f->len <= room) {
			if (f->len)
				memcpy(line + fill, f->text, f->len);
			fill += f->len;
		} else {
			int const e = !dstr_cat_n(out, line, fill) ? ENOMEM
			            : f->base ? pipe_print_number(f, out)
			            : dstr_cat_n(out, f->text, f->len) ? 0 : ENOMEM;
			if (e)
				return e;
			fill = 0;
		}
		char const end = i + 1 < n ? (char)f->sep : '\n';
		if (end)
			line[fill++] = end;
	}
	return dstr_cat_n(out, line, fill) ? 0 : ENOMEM;
}
