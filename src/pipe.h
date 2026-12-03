/** @file pipe.h
 *
 * Pipes of records between the calls of a pipeline (src/pipeline.h), and
 * records as text. A record is a row of fields. A field is a whole number
 * of any size, in limbs, or a text, and it says how the record prints it:
 * a number in its base, after the prefix of the base or without it, at the
 * width of so many bits in a base that is a power of two, and the byte
 * after the field. A call that reads a record of a pipe gets views of its
 * fields in the buffer of the pipe, so nothing is copied or converted
 * between the calls of a pipeline.
 *
 * Text is made only where it is needed. A record prints as a line of text
 * for the output of a call (pipe_print()). A line of text splits into a
 * record of text fields, one for each run of bytes that are no space or
 * tab (pipe_split()), and a call that needs a number of a text field reads
 * it then (pipe_field_number()).
 *
 * The fields and their functions above the line that says so are the
 * interface of a plugin (src/plugin.h), which reads and writes records with
 * the call API (src/mcp.h).
 */
#ifndef ASKAI_SRC_PIPE_H_
#define ASKAI_SRC_PIPE_H_

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "compat.h"
#include "cstr_view.h"
#include "numeral.h"

struct dstr;

/** The bit of the base of a number field that prints the number after
 *  the prefix of its base, as numeral_read() reads it: 0b in the base 2,
 *  0 in the base 8 and 0x in the base 16.
 */
enum : uint16_t { PIPE_PREFIX = 1U << 8 };

/** The bases that have a prefix, a bit for each. */
enum : uint64_t { PIPE_PREFIXED = UINT64_C(1) << 2 | UINT64_C(1) << 8 | UINT64_C(1) << 16 };

/** A field of a record, or a view of one. */
struct pipe_field {
	union {
		uint64_t const *limbs;  /**< a number: its limbs, the lowest first */
		char const     *text;   /**< a text: its bytes */
	};
	size_t   len;    /**< the limbs of a number, or the bytes of a text */
	uint32_t width;  /**< the bits whose digits a number in a base that is a
	                      power of two prints at least, with zeros before its
	                      own; 0 for its own digits alone */
	uint16_t base;   /**< 0 for a text, else the base of the number, from 2
	                      to NUMERAL_BASE_MAX, with PIPE_PREFIX if it prints
	                      after its prefix */
	uint16_t sep;    /**< the byte that prints after the field: ' ', '\t'
	                      or '.', or 0 after the last field of a record */
};

/** Returns a field of the number of @p len limbs at @p limbs, which prints
 *  in the base @p base, with PIPE_PREFIX after its prefix, at the width of
 *  @p width bits, then @p sep.
 */
static const_inline struct pipe_field
pipe_number (uint64_t const *limbs,
             size_t          len,
             uint16_t        base,
             uint32_t        width,
             uint16_t        sep)
{
	return (struct pipe_field){
		.limbs = limbs, .len = len, .width = width, .base = base, .sep = sep
	};
}

/** Returns a field of the text @p text, which prints as it is, then @p sep. */
static const_inline struct pipe_field
pipe_text (struct cstr_view text,
           uint16_t         sep)
{
	return (struct pipe_field){ .text = text.data, .len = text.len, .sep = sep };
}

/** Stores the field @p field as a number in the @p max limbs at @p n, and
 *  the limbs of the number in @p *len, as numeral_read() does. A text field
 *  is read as numeral_read() reads it in the base 0, and a negative number
 *  stands for its two's complement in @p bits bits. Returns 0, the error of
 *  numeral_read() for a text field, or ERANGE for a number field of more
 *  than @p max limbs. A reader that needs no copy reads field->limbs.
 */
static inline int
pipe_field_number (struct pipe_field const *field,
                   uint64_t                *n,
                   size_t                   max,
                   size_t                  *len,
                   size_t                   bits)
{
	if (!field->base)
		return numeral_read(n, max, len, cstr_view_n(field->text, field->len), 0, bits);
	size_t used = field->len;
	while (used && !field->limbs[used - 1])
		--used;
	*len = 0;
	memset(n, 0, max * sizeof *n);
	if (used > max)
		return ERANGE;
	if (used)
		memcpy(n, field->limbs, used * sizeof *n);
	*len = used;
	return 0;
}

/* The rest of this file is askai's side. A plugin does not use it. */

enum {
	PIPE_LIMIT = 8192,      /**< words of a pipe at which its writer yields:
	                             64 KiB */
	PIPE_MAX   = 2U << 20,  /**< words of a pipe at most: 16 MiB */
};

/** A pipe: the words of its records from head to tail, in a buffer of cap
 *  words. A zeroed pipe is empty.
 */
struct pipe {
	uint64_t *words;
	size_t    cap;
	size_t    head;   /**< the first word that is not read */
	size_t    tail;   /**< the end of the words written */
	uint64_t  ended;  /**< bool: the writer has ended; widened over the
	                       padding */
};

/**
 * Appends a record of the @p n fields at @p fields to @p p, from 1 to
 * UINT16_MAX fields, each of less than 4 GiB. A write may take @p p past
 * PIPE_LIMIT words, and the writer then yields (pipe_full()). Returns 0,
 * EINVAL for a field of another base or separator, or with a prefix or a
 * width that its base does not have, EFBIG if
 * @p p would hold more than PIPE_MAX words, or ENOMEM. After an error,
 * @p p is unchanged.
 */
extern int
pipe_append (struct pipe             *p,
             struct pipe_field const *fields,
             size_t                   n);

/**
 * Reads the next record of @p p: stores views of its first fields, at most
 * @p max, at @p fields, and their number in @p *n. The views stay valid
 * until the next write of @p p. Returns 0, EAGAIN if @p p has no record
 * and its writer has not ended, or ENODATA if it has ended.
 */
extern int
pipe_take (struct pipe       *p,
           struct pipe_field *fields,
           size_t             max,
           size_t            *n);

/** Moves the records of @p src to the end of @p dst, in their order, and
 *  leaves @p src empty. If @p dst is empty, the two swap their buffers, and
 *  no record is copied. The end of each pipe stays. Returns 0, EFBIG if
 *  @p dst would hold more than PIPE_MAX words, or ENOMEM; then both pipes
 *  are unchanged.
 */
extern int
pipe_move (struct pipe *dst,
           struct pipe *src);

/** Returns true if @p p holds PIPE_LIMIT words or more. */
static inline bool
pipe_full (struct pipe const *p)
{
	return p->tail - p->head >= PIPE_LIMIT;
}

/** Frees the buffer of @p p and empties it. */
extern void
pipe_fini (struct pipe *p);

/**
 * Stores at @p fields the text fields of the line @p line: one for each
 * run of bytes that are no space, tab or carriage return, at most @p max.
 * The separator of a field is the byte after it, a space or a tab, and 0
 * after the last field that is stored. Returns the number of the fields
 * stored, which view the bytes of @p line.
 */
extern size_t
pipe_split (struct cstr_view   line,
            struct pipe_field *fields,
            size_t             max);

/**
 * Appends to @p out the record of the @p n fields at @p fields as a line of
 * text: each field as its form says, then its separator, and a newline at
 * the end. Returns 0, EINVAL for a field that pipe_append() refuses, or
 * ENOMEM.
 */
extern int
pipe_print (struct pipe_field const *fields,
            size_t                   n,
            struct dstr             *out);

#endif /* ASKAI_SRC_PIPE_H_ */
