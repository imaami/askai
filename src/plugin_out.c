/** @file plugin_out.c
 */
#include <errno.h>

#include "mcp.h"
#include "plugin_out.h"

void
plugin_out_flush (struct plugin_out *out)
{
	size_t taken = 0;

	if (!out->e && out->len)
		out->e = mcp_slot_write(out->slot,
		                        cstr_view_n(out->text, out->len), 0,
		                        &taken);
	out->len = 0;
}

void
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

	size_t taken = 0;

	if (!out->e)
		out->e = mcp_slot_write(out->slot, cstr_view_n(text, len), 0,
		                        &taken);
}

void
plugin_out_end (struct plugin_out *out)
{
	static_assert(TOOL_OUTPUT_MAX == 16U << 20, "the size in the text");
	plugin_out_flush(out);
	if (out->e == EFBIG)
		mcp_slot_tell(out->slot, CSTR_VIEW("The output would be over 16 MiB."), TOOL_FAILED);
	else if (out->e)
		mcp_slot_fail(out->slot, out->e);
	else
		mcp_slot_finish(out->slot, 0);
}
