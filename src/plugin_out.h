/** @file plugin_out.h
 *
 * The output of a call of a plugin's tool that the call appends in many
 * small pieces. The pieces are appended to a text of less than a page,
 * and mcp_slot_write() copies the text to the call when the text is full.
 * The functions call only mcp_slot_write() and the functions of
 * src/mcp.h that end a call, which askai exports, so a plugin can use
 * them. plugin_out_printf() also calls util_text_printf_() of src/util.c,
 * which a plugin that uses the macro lists in its sources.
 */
#ifndef ASKAI_SRC_PLUGIN_OUT_H_
#define ASKAI_SRC_PLUGIN_OUT_H_

#include <stdint.h>

#include "compat.h"
#include "util.h"

struct mcp_slot;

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
static force_inline struct plugin_out
plugin_out (struct mcp_slot *slot)
{
	return (struct plugin_out){ .slot = slot };
}

/** @brief Copies the text of @p out to the call, and empties the text.
 * @param out The output of a call.
 */
extern void
plugin_out_flush (struct plugin_out *out);

/** @brief Appends the @p len bytes at @p text to the output @p out. A text
 *         longer than the storage of @p out is copied to the call at once.
 */
extern void
plugin_out_put (struct plugin_out *out,
                char const        *text,
                size_t             len);

/** @brief Copies the text of @p out to the call, and ends the call with
 *         its output. After an error of the output, the call fails: with a
 *         text if the output would be over TOOL_OUTPUT_MAX bytes, else as
 *         mcp_slot_fail() ends it.
 * @param out The output of a call.
 */
extern void
plugin_out_end (struct plugin_out *out);

/** Appends a text of at most @p max bytes to the output @p out, as
 *  printf() formats it. @p max is less than the storage of @p out.
 */
#define plugin_out_printf(out, max, ...)                                \
        ((out)->len + (max) > sizeof (out)->text                        \
         ? plugin_out_flush(out) : (void)0,                             \
         util_text_printf_(&(out)->len, (out)->text,                    \
                           sizeof (out)->text, __VA_ARGS__))

#endif /* ASKAI_SRC_PLUGIN_OUT_H_ */
