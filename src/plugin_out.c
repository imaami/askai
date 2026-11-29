/** @file plugin_out.c
 */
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

	// TODO: should this really happen if @ref mcp_slot_write() fails?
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
