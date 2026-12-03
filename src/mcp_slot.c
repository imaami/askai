/** @file mcp_slot.c
 *
 * The functions of a slot that need nothing but the slot, the records that
 * a call reads and writes, and the nested calls of a call (mcp_slot.h). A
 * nested call runs in a slot of its own, which mcp_slot_nested_start()
 * allocates beside a step that starts the call, so that the call never
 * starts inside a function of the call that started it. The nested call ends as a call of a turn does
 * (mcp_slot_done() of src/mcp.c), whose last act for the role ROLE_NESTED
 * is mcp_slot_nested_end().
 */
#include <errno.h>
#include <stdlib.h>

#include <json-c/json.h>

#include "clk.h"
#include "compat.h"
#include "dstr.h"
#include "jb.h"
#include "mcp.h"
#include "mcp_slot.h"
#include "pipe.h"
#include "task.h"

/* The records that a call reads and writes: the text of its argument
 * input, which it reads a line at a time, and the text of a record that it
 * prints into its output.
 */
struct mcp_slot_io {
	struct dstr         text;   /* a printed record; its storage stays for
	                               reuse */
	struct json_object *input;  /* the string of the argument input, or
	                               nullptr */
	size_t              at;     /* the bytes of input that are read */
	uint64_t            line;   /* the lines of input that are read */
};

/* The slot of a nested call. */
struct mcp_nested {
	struct mcp_slot  slot;    /* the call, in the role ROLE_NESTED */
	struct loop_step start;   /* the step that starts the call */
	struct mcp_slot *parent;  /* the call that started it */
};

void *
mcp_slot_instance (struct mcp_slot const *slot)
{
	return slot ? slot->inst : nullptr;
}

bool
mcp_slot_from_client (struct mcp_slot const *slot)
{
	return slot && slot->role == ROLE_OWN;
}

void **
mcp_slot_own (struct mcp_slot *slot)
{
	return slot ? &slot->own : nullptr;
}

struct cstr_view
mcp_slot_answer (struct mcp_slot const *slot)
{
	return cstr_view_dstr(&slot->answer);
}

void
mcp_slot_lend (struct mcp_slot  *slot,
               struct cstr_view  text)
{
	slot->lent = span((unsigned char *)(uintptr_t)text.data, text.len);
}

/* Returns the record input and output of the call in @p slot, which it
 * creates if the call has none. Returns nullptr if memory runs out.
 */
static struct mcp_slot_io *
mcp_slot_io (struct mcp_slot *slot)
{
	if (!slot->io) {
		slot->io = malloc(sizeof *slot->io);
		if (slot->io)
			*slot->io = (struct mcp_slot_io){ .text = DSTR_INIT };
	}
	return slot->io;
}

int
mcp_slot_open (struct mcp_slot    *slot,
               struct json_object *args)
{
	struct json_object *const input = jb_get(args, "input");
	if (!json_object_is_type(input, json_type_string))
		return 0;
	struct mcp_slot_io *const io = mcp_slot_io(slot);
	if (!io)
		return ENOMEM;
	/* askai frees the arguments with jb_reaper_add(), which only drops
	 * its reference to a string, so this reference keeps the string. */
	json_object_put(io->input);
	*io = (struct mcp_slot_io){ .text = io->text, .input = json_object_get(input) };
	return 0;
}

void
mcp_slot_shut (struct mcp_slot *slot)
{
	struct mcp_slot_io *const io = slot->io;
	if (!io)
		return;
	json_object_put(io->input);
	dstr_cleanup(&io->text);
	free(io);
	slot->io = nullptr;
}

int
mcp_slot_emit (struct mcp_slot         *slot,
               struct pipe_field const *fields,
               size_t                   n)
{
	int e = mcp_slot_live(slot, 0, 0);
	if (e)
		return e;
	if (!fields)
		return EFAULT;
	if (!n)
		return EINVAL;
	struct mcp_slot_io *const io = mcp_slot_io(slot);
	if (!io)
		return ENOMEM;
	dstr_clear(&io->text);
	e = pipe_print(fields, n, &io->text);
	size_t taken = 0;
	return e ? e : mcp_slot_write(slot, cstr_view_dstr(&io->text), 0, &taken);
}

/* Reads the next record of the input of the call in @p slot: stores views
 * of its fields, at most @p max, at @p fields, their number in @p *n and
 * the place of the record in @p *line. Returns 0, or ENODATA at the end of
 * the input.
 */
static int
mcp_slot_next (struct mcp_slot   *slot,
               struct pipe_field *fields,
               size_t             max,
               size_t            *n,
               uint64_t          *line)
{
	struct mcp_slot_io *const io = slot->io;
	if (!io || !io->input)
		return ENODATA;
	struct cstr_view const text = jb_view(io->input);
	while (io->at < text.len) {
		struct cstr_view rest = cstr_view_slice(text, io->at, SIZE_MAX);
		if (cstr_view_cut(&rest, '\n', &rest))
			io->at += rest.len + 1;
		else
			io->at = text.len;
		++io->line;
		*n = pipe_split(rest, fields, max);
		if (*n) {
			*line = io->line;
			return 0;
		}
	}
	return ENODATA;
}

bool
mcp_slot_records (struct mcp_slot *slot,
                  mcp_record_fn   *fn,
                  void            *call)
{
	static_assert(TOOL_OUTPUT_MAX == 16U << 20, "the size in the text");
	if (mcp_slot_live(slot, 0, 0) || !fn)
		return false;
	struct loop *const loop = mcp_slot_loop(slot);
	size_t const room = loop_room(loop, LOOP_PARSE);
	uint64_t const until = clk_monotonic_ns() + TASK_SLICE_NS;
	size_t parsed = 0;
	int e = 0;
	for (bool first = true; ; first = false) {
		if (!first && (parsed >= room || clk_monotonic_ns() >= until)) {
			(void)mcp_slot_ready(slot);
			return true;
		}
		struct pipe_field fields[MCP_FIELDS];
		size_t n = 0;
		uint64_t line = 0;
		size_t const at = slot->io ? slot->io->at : 0;
		e = mcp_slot_next(slot, fields, MCP_FIELDS, &n, &line);
		size_t const bytes = slot->io ? slot->io->at - at : 0;
		(void)loop_work(loop, LOOP_PARSE, bytes);
		parsed += bytes;
		if (e)
			break;
		/* fn can end the call, and its kind's drop() can free call. */
		e = fn(call, fields, n, line);
		if (e || mcp_slot_live(slot, 0, 0))
			break;
	}
	if (e == ENODATA)
		(void)mcp_slot_finish(slot, 0);
	else if (e == EFBIG)
		(void)mcp_slot_tell(slot, CSTR_VIEW("The output would be over 16 MiB."), TOOL_FAILED);
	else if (e)
		(void)mcp_slot_fail(slot, e);
	return false;
}

/* The step of a nested call that starts the call. */
static void
mcp_slot_nested_begin (struct loop      *loop,
                       struct loop_step *step)
{
	(void)loop;
	struct mcp_nested *const n = container_of(step, struct mcp_nested, start);
	/* Last, as the start may end the request, which frees n. */
	mcp_slot_start(&n->slot, n->slot.args);
}

int
mcp_slot_nested_start (struct mcp_slot    *slot,
                       uint32_t            tool,
                       struct json_object *args)
{
	int e = mcp_slot_live(slot, 0, 0);
	if (!e && slot->nested && !flag_how(slot->nested->flags))
		e = EBUSY;
	struct mcp_nested *n = slot && slot->nested
	                     ? container_of(slot->nested, struct mcp_nested, slot) : nullptr;
	if (!e && !n) {
		n = malloc(sizeof *n);
		if (!n) {
			e = ENOMEM;
		} else {
			*n = (struct mcp_nested){
				.slot = mcp_slot(slot->req, ROLE_NESTED),
				.start.fn = mcp_slot_nested_begin,
				.parent = slot,
			};
			slot->nested = &n->slot;
		}
	}
	if (e) {
		json_object_put(args);
		return e;
	}
	/* The nested call that ended before lets go of its call, its arguments
	 * and its output. The storage of its output stays for reuse. */
	json_object_put(n->slot.args);
	mcp_slot_reset(&n->slot);
	n->slot.tool = (uint8_t)tool;
	n->slot.args = args;
	loop_ready_bulk(mcp_slot_loop(slot), &n->start);
	return 0;
}

int
mcp_slot_nested_output (struct mcp_slot const *slot,
                        struct cstr_view      *output)
{
	if (!slot || !output)
		return EFAULT;
	*output = cstr_view(nullptr);
	struct mcp_slot const *const nested = slot->nested;
	if (!nested)
		return ENOENT;
	uint16_t const how = flag_how(nested->flags);
	if (!how)
		return EINPROGRESS;
	*output = cstr_view_span(mcp_slot_output(nested));
	return how == FLAG_COMPLETED ? 0 : EIO;
}

void
mcp_slot_nested_end (struct mcp_slot *slot)
{
	(void)mcp_slot_ready(container_of(slot, struct mcp_nested, slot)->parent);
}

void
mcp_slot_nested_free (struct mcp_slot *slot)
{
	struct mcp_slot *const nested = slot->nested;
	if (!nested)
		return;
	slot->nested = nullptr;
	struct mcp_nested *const n = container_of(nested, struct mcp_nested, slot);
	mcp_slot_release(nested);
	loop_unready(&n->start);
	json_object_put(nested->args);
	dstr_cleanup(&nested->answer);
	free(n);
}
