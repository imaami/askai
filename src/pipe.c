/** @file pipe.c
 *
 * Pipes of records, and records as text (pipe.h). A record is words in
 * the buffer of its pipe: a header with the number of its fields and of
 * its words, then for each field two header words, its length and width,
 * then its form and separator, and its limbs, or its bytes in whole words.
 */
#include <stdlib.h>
#include <string.h>

#include "dstr.h"
#include "pipe.h"
#include "util.h"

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
	return sep && f->form < PIPE_FORMS && f->len <= UINT32_MAX;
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
		*at++ = f->form | (uint64_t)f->sep << 16;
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
		uint64_t const size = *at++;
		uint64_t const how = *at++;
		struct pipe_field *const f = &fields[i];
		*f = (struct pipe_field){
			.len   = (uint32_t)size,
			.width = (uint32_t)(size >> 32),
			.form  = (uint16_t)how,
			.sep   = (uint16_t)(how >> 16),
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

/* Appends the number of the field @p f to @p out as its form says.
 * Returns 0 or ENOMEM.
 */
static int
pipe_print_number (struct pipe_field const *f,
                   struct dstr             *out)
{
	static char const *const prefix[] = { [PIPE_0X] = "0x", [PIPE_0B] = "0b" };
	static uint8_t const base[] = {
		[PIPE_DEC] = 10, [PIPE_HEX] = 16, [PIPE_0X] = 16, [PIPE_0B] = 2
	};
	if (prefix[f->form] && !dstr_cat(out, prefix[f->form]))
		return ENOMEM;
	size_t const digits = f->form == PIPE_DEC ? 0 : f->form == PIPE_0B ? f->width
	                    : ((size_t)f->width + 3) / 4;
	return numeral_print(f->limbs, f->len, base[f->form], digits, out);
}

int
pipe_print (struct pipe_field const *fields,
            size_t                   n,
            struct dstr             *out)
{
	/* The fields go into line, which goes into out when the record ends:
	 * a record of short fields is one append. A field that does not fit,
	 * or a number of more than one limb or with a prefix, goes into out
	 * after what line holds. line keeps a byte for each separator. */
	char line[256];
	size_t fill = 0;
	for (size_t i = 0; i < n; ++i) {
		struct pipe_field const *const f = &fields[i];
		if (!pipe_valid(f))
			return EINVAL;
		size_t const room = sizeof line - 1 - fill;
		if (f->form == PIPE_DEC && f->len <= 1 && room >= UTIL_DECIMAL) {
			char digits[UTIL_DECIMAL];
			struct cstr_view const v =
				util_decimal(digits + sizeof digits, f->len ? f->limbs[0] : 0, 0);
			memcpy(line + fill, v.data, v.len);
			fill += v.len;
		} else if (f->form == PIPE_TEXT && f->len <= room) {
			if (f->len)
				memcpy(line + fill, f->text, f->len);
			fill += f->len;
		} else {
			int const e = !dstr_cat_n(out, line, fill) ? ENOMEM
			            : f->form != PIPE_TEXT ? pipe_print_number(f, out)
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
