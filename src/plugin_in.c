/** @file plugin_in.c
 *
 * The argument input of a call of a plugin's tool (plugin_in.h).
 */
#include <json-c/json.h>

#include "clk.h"
#include "jb.h"
#include "loop_export.h"
#include "mcp.h"
#include "plugin_in.h"

struct plugin_in
plugin_in (struct json_object *text)
{
	return (struct plugin_in){ .text = json_object_get(text) };
}

void
plugin_in_fini (struct plugin_in *in)
{
	json_object_put(in->text);
	in->text = nullptr;
}

/* Returns the item of the next line of @p in, @p text, that has an item,
 * or a view without data at the end of the text.
 */
static struct cstr_view
plugin_in_next (struct plugin_in *in,
                struct cstr_view  text)
{
	while (in->at < text.len) {
		struct cstr_view line = cstr_view_slice(text, in->at, SIZE_MAX);
		if (cstr_view_cut(&line, '\n', &line))
			in->at += line.len + 1;
		else
			in->at = text.len;
		++in->line;
		size_t skip = 0;
		while (skip < line.len && (line.data[skip] == ' ' || line.data[skip] == '\t'))
			++skip;
		size_t end = skip;
		while (end < line.len && line.data[end] != ' ' && line.data[end] != '\t' &&
		       line.data[end] != '\r')
			++end;
		if (end > skip)
			return cstr_view_slice(line, skip, end - skip);
	}
	return cstr_view(nullptr);
}

bool
plugin_in_slice (struct plugin_in  *in,
                 struct plugin_out *out,
                 plugin_in_fn      *fn,
                 void              *call)
{
	struct loop *const loop = mcp_slot_loop(out->slot);
	struct cstr_view const text = jb_view(in->text);
	size_t const start = in->at;
	size_t const room = loop_room(loop, LOOP_PARSE);
	uint64_t const until = clk_monotonic_ns() + PLUGIN_IN_SLICE;
	for (bool first = true; !out->e && in->at < text.len; first = false) {
		if (!first && (in->at - start >= room || clk_monotonic_ns() >= until))
			break;
		struct cstr_view const item = plugin_in_next(in, text);
		if (item.data && fn(call, item, in->line))
			return false;
	}
	(void)loop_work(loop, LOOP_PARSE, in->at - start);
	if (in->at < text.len && !out->e)
		return !mcp_slot_ready(out->slot);
	plugin_out_end(out);
	return false;
}
