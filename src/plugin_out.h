/** @file plugin_out.h
 *
 * The output of a call of a plugin's tool that the call appends in many
 * small pieces. The pieces are appended to a text of less than a page,
 * and mcp_slot_write() copies the text to the call when the text is full.
 * The functions are static inline and call only mcp_slot_write(), which
 * askai exports, so a plugin can use them. plugin_out_printf() also calls
 * util_text_printf_() of src/util.c, which a plugin that uses the macro
 * lists in its sources.
 */
#ifndef ASKAI_SRC_PLUGIN_OUT_H_
#define ASKAI_SRC_PLUGIN_OUT_H_

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "compat.h"
#include "cstr_view.h"
#include "mcp.h"
#include "util.h"

/** The output of a call. A plugin can store an error of its own in e:
 *  nothing is copied to the call after an error.
 */
struct plugin_out {
	struct mcp_slot *slot;  /**< the slot of the call */
	int              e;     /**< the first error of mcp_slot_write() */
	uint32_t         len;   /**< the bytes in text */
	char             text[4096 - 16];
};

/** Returns the empty output of the call in @p slot. */
static const_inline struct plugin_out
plugin_out (struct mcp_slot *slot)
{
	return (struct plugin_out){ .slot = slot };
}

/** Copies the text of @p out to the call, and empties the text. */
static inline void
plugin_out_flush (struct plugin_out *out)
{
	size_t taken;

	if (!out->e && out->len)
		out->e = mcp_slot_write(out->slot,
		                        cstr_view_n(out->text, out->len), 0,
		                        &taken);
	out->len = 0;
}

/** Appends the @p len bytes at @p text to the output @p out. A text that
 *  is longer than the storage of @p out is copied to the call at once.
 */
static inline void
plugin_out_put (struct plugin_out *out,
                char const        *text,
                size_t             len)
{
	if (len > sizeof out->text - out->len)
		plugin_out_flush(out);
	if (len <= sizeof out->text) {
		memcpy(out->text + out->len, text, len);
		out->len += (uint32_t)len;
		return;
	}

	size_t taken;

	if (!out->e)
		out->e = mcp_slot_write(out->slot, cstr_view_n(text, len), 0,
		                        &taken);
}

/** Appends a text of at most @p max bytes to the output @p out, as
 *  printf() formats it. @p max is less than the storage of @p out.
 */
#define plugin_out_printf(out, max, ...)                                \
        ((out)->len + (max) > sizeof (out)->text                        \
         ? plugin_out_flush(out) : (void)0,                             \
         util_text_printf_(&(out)->len, (out)->text,                    \
                           sizeof (out)->text, __VA_ARGS__))

#endif /* ASKAI_SRC_PLUGIN_OUT_H_ */
