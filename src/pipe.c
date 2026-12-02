/** @file pipe.c
 *
 * Pipes of records, and records as text (pipe.h). A record is words in
 * the buffer of its pipe: a header with the number of its fields and of
 * its words, then for each field a header with its length, digits, form
 * and separator, and its limbs, or its bytes in whole words.
 */
#include <stdlib.h>
#include <string.h>

#include "dstr.h"
#include "pipe.h"

/* The words of the payload of the field @p f. */
static size_t
pipe_payload (struct pipe_field const *f)
{
	return f->form == PIPE_TEXT ? ((size_t)f->len + 7) / 8 : f->len;
}

/* Returns true if @p f is a field that a pipe takes. */
static bool
pipe_valid (struct pipe_field const *f)
{
	bool const sep = !f->sep || f->sep == ' ' || f->sep == '\t' || f->sep == '.';
	return sep && f->form < PIPE_FORMS &&
	       (f->form == PIPE_TEXT || (f->len <= NUMERAL_LIMBS && f->digits <= NUMERAL_BITS));
}

int
pipe_append (struct pipe             *p,
             struct pipe_field const *fields,
             size_t                   n)
{
	if (!n || n > UINT16_MAX)
		return EINVAL;
	size_t need = 1 + n;
	for (size_t i = 0; i < n; ++i) {
		if (!pipe_valid(&fields[i]))
			return EINVAL;
		need += pipe_payload(&fields[i]);
	}
	if (p->tail - p->head + need > PIPE_MAX)
		return EFBIG;
	if (p->tail + need > p->cap && p->head) {
		/* The words that are read make room. */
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
	uint64_t *at = p->words + p->tail;
	*at++ = need | (uint64_t)n << 32;
	for (size_t i = 0; i < n; ++i) {
		struct pipe_field const *const f = &fields[i];
		*at++ = f->len | (uint64_t)f->digits << 32 | (uint64_t)f->form << 48 |
		        (uint64_t)f->sep << 56;
		size_t const words = pipe_payload(f);
		if (words) {
			/* The last word of a text is zero beyond its bytes. */
			at[words - 1] = 0;
			memcpy(at, f->form == PIPE_TEXT ? (void const *)f->text : f->limbs,
			       f->form == PIPE_TEXT ? f->len : words * sizeof *at);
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
		uint64_t const word = *at++;
		struct pipe_field *const f = &fields[i];
		*f = (struct pipe_field){
			.len    = (uint32_t)word,
			.digits = (uint16_t)(word >> 32),
			.form   = (uint8_t)(word >> 48),
			.sep    = (uint8_t)(word >> 56),
		};
		if (f->form == PIPE_TEXT)
			f->text = (char const *)at;
		else
			f->limbs = at;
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

/* Appends the number of the field @p f to @p out as its form says.
 * Returns false if memory runs out.
 */
static bool
pipe_print_number (struct pipe_field const *f,
                   struct dstr             *out)
{
	static char const *const prefix[] = { [PIPE_0X] = "0x", [PIPE_0B] = "0b" };
	uint64_t number[NUMERAL_LIMBS] = {};
	if (f->len)
		memcpy(number, f->limbs, f->len * sizeof *number);
	struct numeral_text const text =
		f->form == PIPE_DEC ? numeral_decimal(number)
		: numeral_digits(number, f->form == PIPE_0B ? 1 : 4, f->digits ? f->digits : 1);
	return (!prefix[f->form] || dstr_cat(out, prefix[f->form])) && dstr_cat(out, text.text);
}

int
pipe_print (struct pipe_field const *fields,
            size_t                   n,
            struct dstr             *out)
{
	for (size_t i = 0; i < n; ++i) {
		struct pipe_field const *const f = &fields[i];
		if (!pipe_valid(f))
			return EINVAL;
		bool const ok = f->form == PIPE_TEXT ? dstr_cat_n(out, f->text, f->len) != nullptr
		                                     : pipe_print_number(f, out);
		char const end = i + 1 < n ? (char)f->sep : '\n';
		if (!ok || (end && !dstr_cat_n(out, &end, 1)))
			return ENOMEM;
	}
	return 0;
}
