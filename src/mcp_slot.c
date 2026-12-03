/** @file mcp_slot.c
 *
 * The functions of a slot that need nothing but the slot, the records that
 * a call reads and writes, and the stages of a pipeline (mcp_slot.h).
 *
 * The stages of a pipeline are calls in slots of their own, which
 * mcp_slot_stages() allocates with a step for each that starts its call,
 * so that a call never starts inside a function of another call. A pipe
 * joins each stage to the next, and a stage that waits for a record of its
 * pipe, or for room in the pipe that it writes, parks until the other
 * stage queues its step. A stage ends as a call of a turn does
 * (mcp_slot_done() of src/mcp.c), whose last act for the role ROLE_STAGE is
 * mcp_slot_stage_end().
 *
 * The steps of a stage can run on an idle loop (src/mcp_away.h), where the
 * stand-in of the stage reads and writes pipes of its own. The pipes
 * between the stages stay on the loop of the pipeline, and only that loop
 * touches them: it moves the records of the stand-in in batches, between
 * the trips of the stand-in (mcp_slot_stage_trade()).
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
/* The bytes of printed records that mcp_slot_emit() holds before it
 * writes them to the output of a call. */
enum { MCP_SLOT_PRINTED = 4096 };

struct mcp_slot_io {
	struct dstr         text;   /* the printed records that are not
	                               written yet; its storage stays for
	                               reuse */
	struct json_object *input;  /* the string of the argument input, or
	                               nullptr */
	struct dstr         copy;   /* a copy of the string of input, in
	                               place of input, once the call can
	                               move to another loop */
	size_t              at;     /* the bytes of input that are read */
	uint64_t            line;   /* the lines of input that are read */
};

/* The stages of a pipeline and the pipes between them. */
struct mcp_stages {
	struct mcp_slot  *parent;   /* the call of the pipeline */
	struct mcp_link  *links;    /* n - 1 pipes */
	size_t            n;        /* the stages */
	size_t            failed;   /* the stage that failed, or n */
	struct mcp_stage  stages[]; /* n stages */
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
	slot->lent = text;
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
			*slot->io = (struct mcp_slot_io){ .text = DSTR_INIT, .copy = DSTR_INIT };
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
	*io = (struct mcp_slot_io){
		.text = io->text, .input = json_object_get(input), .copy = io->copy,
	};
	dstr_clear(&io->text);
	dstr_clear(&io->copy);
	return 0;
}

int
mcp_slot_detach (struct mcp_slot *slot)
{
	struct mcp_slot_io *const io = slot->io;
	if (!io || !io->input)
		return 0;
	struct cstr_view const text = jb_view(io->input);
	if (text.len && !dstr_cat_n(&io->copy, text.data, text.len))
		return ENOMEM;
	json_object_put(io->input);
	io->input = nullptr;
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
	dstr_cleanup(&io->copy);
	free(io);
	slot->io = nullptr;
}

/* Returns the stage of the call in @p slot, a stage or a stand-in, or
 * nullptr if it is neither.
 */
static struct mcp_stage *
mcp_slot_stage (struct mcp_slot *slot)
{
	return slot->role == ROLE_STAGE || slot->role == ROLE_AWAY
	       ? container_of(slot, struct mcp_stage, slot) : nullptr;
}

bool
mcp_slot_piped (struct mcp_slot const *slot)
{
	return slot && (slot->role == ROLE_STAGE || slot->role == ROLE_AWAY) &&
	       container_of(slot, struct mcp_stage const, slot)->in;
}

/* Queues the step of the stage that waits on @p link, if it waits:
 * @p who is MCP_LINK_READER for the reader, or MCP_LINK_WRITER for the
 * writer.
 */
static void
mcp_slot_link_wake (struct mcp_link *link,
                    uint64_t         who)
{
	if (!(link->waits & who))
		return;
	link->waits &= ~who;
	(void)mcp_slot_ready(who == MCP_LINK_READER ? link->reader : link->writer);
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
	/* In a pipeline, the record goes to the next stage as it is. */
	struct mcp_stage *const stage = mcp_slot_stage(slot);
	struct mcp_link *const out = stage ? stage->out : nullptr;
	if (out) {
		e = pipe_append(&out->pipe, fields, n);
		if (!e)
			mcp_slot_link_wake(out, MCP_LINK_READER);
		return e;
	}
	/* The printed records are written a few KiB at a time, and before
	 * any other output of the call (mcp_slot_flush()). */
	struct mcp_slot_io *const io = mcp_slot_io(slot);
	if (!io)
		return ENOMEM;
	size_t const had = dstr_len(&io->text);
	e = pipe_print(fields, n, &io->text);
	if (e) {
		(void)dstr_erase(&io->text, had, SIZE_MAX);
		return e;
	}
	return dstr_len(&io->text) < MCP_SLOT_PRINTED ? 0 : mcp_slot_flush(slot);
}

int
mcp_slot_flush (struct mcp_slot *slot)
{
	struct mcp_slot_io *const io = slot->io;
	if (!io || !dstr_len(&io->text))
		return 0;
	size_t taken = 0;
	int const e = mcp_slot_append(slot, cstr_view_dstr(&io->text), 0, &taken);
	dstr_clear(&io->text);
	return e;
}

/* Appends the records of the lines of link->rest, the text output of the
 * stage that wrote the pipe of @p link, until the pipe is full: the reader
 * takes the rest as it reads (mcp_slot_next()). The pipe ends with the
 * last line. Wakes the reader if it waits. Returns 0 or the error of
 * pipe_append().
 */
static int
mcp_slot_link_feed (struct mcp_link *link)
{
	int e = 0;
	while (!e && link->rest.len && !pipe_full(&link->pipe)) {
		struct cstr_view line = {};
		if (!cstr_view_cut(&link->rest, '\n', &line)) {
			line = link->rest;
			link->rest = (struct cstr_view){};
		}
		struct pipe_field fields[MCP_FIELDS];
		size_t const n = pipe_split(line, fields, MCP_FIELDS);
		if (n)
			e = pipe_append(&link->pipe, fields, n);
	}
	if (!e && !link->rest.len)
		link->pipe.ended = 1;
	mcp_slot_link_wake(link, MCP_LINK_READER);
	return e;
}

/* Reads the next record of the input of the call in @p slot: stores views
 * of its fields, at most @p max, at @p fields, their number in @p *n and
 * the place of the record in @p *line. Returns 0, EAGAIN if a pipe has no
 * record yet, or ENODATA at the end of the input.
 */
static int
mcp_slot_next (struct mcp_slot   *slot,
               struct pipe_field *fields,
               size_t             max,
               size_t            *n,
               uint64_t          *line)
{
	struct mcp_stage *const stage = mcp_slot_stage(slot);
	struct mcp_link *const in = stage ? stage->in : nullptr;
	if (in) {
		/* The text of a writer that has ended becomes records as the
		 * pipe has room. */
		int const fed = !in->rest.len || pipe_full(&in->pipe) ? 0
		              : mcp_slot_link_feed(in);
		if (fed)
			return fed;
		int const e = pipe_take(&in->pipe, fields, max, n);
		*line = e ? 0 : ++stage->taken;
		/* A writer that waits for room goes on once half of the pipe is
		 * free, so that it writes many records at a time. */
		if (in->pipe.tail - in->pipe.head <= PIPE_LIMIT / 2)
			mcp_slot_link_wake(in, MCP_LINK_WRITER);
		if (e == EAGAIN)
			in->waits |= MCP_LINK_READER;
		return e;
	}
	struct mcp_slot_io *const io = slot->io;
	if (!io)
		return ENODATA;
	struct cstr_view const text = io->input ? jb_view(io->input) : cstr_view_dstr(&io->copy);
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
mcp_slot_wait_room (struct mcp_slot *slot)
{
	struct mcp_stage *const stage = slot ? mcp_slot_stage(slot) : nullptr;
	struct mcp_link *const out = stage ? stage->out : nullptr;
	if (!out || !pipe_full(&out->pipe))
		return false;
	out->waits |= MCP_LINK_WRITER;
	return true;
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
		/* A full pipe wakes the stage once its reader has taken records. */
		if (mcp_slot_wait_room(slot))
			return true;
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
		/* The writer of the pipe wakes the stage with its next record. */
		if (e == EAGAIN)
			return true;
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

/* The step of a stage that starts its call. */
static void
mcp_slot_stage_begin (struct loop      *loop,
                      struct loop_step *step)
{
	(void)loop;
	struct mcp_stage *const stage = container_of(step, struct mcp_stage, start);
	/* Last, as the start may end the request, which frees the stage. */
	mcp_slot_start(&stage->slot, stage->slot.args);
}

int
mcp_slot_stages (struct mcp_slot           *slot,
                 uint32_t const            *tools,
                 struct json_object *const *args,
                 size_t                     n)
{
	int e = mcp_slot_live(slot, 0, 0);
	if (!e && (!tools || !args))
		e = EFAULT;
	if (!e && (!n || slot->stages))
		e = EINVAL;
	struct mcp_stages *const g = e ? nullptr : malloc(sizeof *g + n * sizeof *g->stages);
	struct mcp_link *const links = e || n < 2 ? nullptr : calloc(n - 1, sizeof *links);
	if (!e && (!g || (n > 1 && !links)))
		e = ENOMEM;
	if (e) {
		free(g);
		free(links);
		for (size_t k = 0; args && k < n; ++k)
			json_object_put(args[k]);
		return e;
	}
	*g = (struct mcp_stages){ .parent = slot, .links = links, .n = n, .failed = n };
	for (size_t k = 0; k < n; ++k) {
		struct mcp_stage *const stage = &g->stages[k];
		*stage = (struct mcp_stage){
			.slot     = mcp_slot(slot->req, ROLE_STAGE),
			.start.fn = mcp_slot_stage_begin,
			.group    = g,
			.in       = k ? &links[k - 1] : nullptr,
			.out      = k + 1 < n ? &links[k] : nullptr,
		};
		stage->slot.tool = (uint8_t)tools[k];
		stage->slot.args = args[k];
		if (k)
			links[k - 1] = (struct mcp_link){
				.writer = &g->stages[k - 1].slot,
				.reader = &stage->slot,
			};
	}
	slot->stages = g;
	for (size_t k = 0; k < n; ++k)
		loop_ready_bulk(mcp_slot_loop(slot), &g->stages[k].start);
	return 0;
}

int
mcp_slot_staged (struct mcp_slot const *slot,
                 size_t                *stage,
                 struct cstr_view      *output)
{
	if (!slot || !stage || !output)
		return EFAULT;
	*stage = 0;
	*output = cstr_view(nullptr);
	struct mcp_stages const *const g = slot->stages;
	if (!g)
		return ENOENT;
	size_t const k = g->failed < g->n ? g->failed : g->n - 1;
	struct mcp_slot const *const end = &g->stages[k].slot;
	if (g->failed == g->n && !flag_how(end->flags))
		return EINPROGRESS;
	*stage = k;
	*output = mcp_slot_output(end);
	return g->failed < g->n ? EIO : 0;
}

/* Ends the stages of @p g before the stage @p end, but not the stage
 * @p keep, if they have not ended: they count as cancelled, and askai lets
 * go of their calls, as a shell ends the commands of a pipeline.
 */
static void
mcp_slot_stages_stop (struct mcp_stages *g,
                      size_t             end,
                      size_t             keep)
{
	for (size_t k = 0; k < end; ++k) {
		struct mcp_stage *const stage = &g->stages[k];
		if (k == keep || flag_how(stage->slot.flags))
			continue;
		mcp_slot_end(&stage->slot, FLAG_CANCELLED);
		loop_unready(&stage->start);
		mcp_slot_release(&stage->slot);
	}
}

void
mcp_slot_stage_end (struct mcp_slot *slot)
{
	struct mcp_stage *const stage = container_of(slot, struct mcp_stage, slot);
	struct mcp_stages *const g = stage->group;
	size_t const k = (size_t)(stage - g->stages);
	int e = flag_how(slot->flags) == FLAG_FAILED ? EIO : 0;
	/* The text output of a stage that writes a pipe is records of its
	 * lines, the end of the input of the next stage, which go into the
	 * pipe as it has room. */
	if (!e && stage->out) {
		stage->out->rest = mcp_slot_output(slot);
		e = mcp_slot_link_feed(stage->out);
		if (e) {
			dstr_clear(&slot->answer);
			slot->lent = (struct cstr_view){};
			mcp_slot_end(slot, FLAG_FAILED);
			(void)cstr_view_store(e == EFBIG ? CSTR_VIEW("The output would be over 16 MiB.")
			                                 : CSTR_VIEW("Out of memory."), &slot->answer);
		}
	}
	if (e) {
		/* pipefail: the pipeline fails, and its other stages end. */
		if (g->failed == g->n)
			g->failed = k;
		mcp_slot_stages_stop(g, g->n, k);
		(void)mcp_slot_ready(g->parent);
		return;
	}
	/* A stage that ends before its input does ends the stages before it,
	 * as a broken pipe does. */
	mcp_slot_stages_stop(g, k, k);
	if (k + 1 == g->n)
		(void)mcp_slot_ready(g->parent);
}

int
mcp_slot_stage_trade (struct mcp_slot  *slot,
                      struct mcp_stage *mirror)
{
	struct mcp_stage *const stage = container_of(slot, struct mcp_stage, slot);
	bool waits = false;
	/* The records go to the next stage, unless its pipe is full or cannot
	 * hold them too: the reader wakes the stage once it has taken
	 * records. */
	struct mcp_link *const out = stage->out;
	struct pipe *const owed = out ? &mirror->out->pipe : nullptr;
	if (owed && owed->head < owed->tail) {
		int const e = pipe_full(&out->pipe) ? EFBIG : pipe_move(&out->pipe, owed);
		if (e == ENOMEM)
			return e;
		if (e) {
			out->waits |= MCP_LINK_WRITER;
			waits = true;
		} else {
			mirror->out->waits = 0;
			mcp_slot_link_wake(out, MCP_LINK_READER);
		}
	}
	struct mcp_link *const in = stage->in;
	if (!in || flag_how(mirror->slot.flags))
		return waits ? EAGAIN : 0;
	/* The text of a writer that has ended becomes records as the pipe has
	 * room, and the records go to the stand-in, unless they would be too
	 * many for one pipe: the stand-in reads its own first. */
	struct mcp_link *const got = mirror->in;
	in->waits &= ~MCP_LINK_READER;
	int e = !in->rest.len || pipe_full(&in->pipe) ? 0 : mcp_slot_link_feed(in);
	if (e)
		return e;
	e = pipe_move(&got->pipe, &in->pipe);
	if (e == ENOMEM)
		return e;
	if (!e) {
		got->pipe.ended = in->pipe.ended;
		mcp_slot_link_wake(in, MCP_LINK_WRITER);
	}
	if (got->waits) {
		if (got->pipe.head < got->pipe.tail || got->pipe.ended) {
			got->waits = 0;
		} else {
			in->waits |= MCP_LINK_READER;
			waits = true;
		}
	}
	return waits ? EAGAIN : 0;
}

void
mcp_slot_stages_free (struct mcp_slot *slot)
{
	struct mcp_stages *const g = slot->stages;
	if (!g)
		return;
	slot->stages = nullptr;
	for (size_t k = 0; k < g->n; ++k) {
		struct mcp_stage *const stage = &g->stages[k];
		loop_unready(&stage->start);
		mcp_slot_release(&stage->slot);
		json_object_put(stage->slot.args);
		dstr_cleanup(&stage->slot.answer);
	}
	for (size_t k = 0; k + 1 < g->n; ++k)
		pipe_fini(&g->links[k].pipe);
	free(g->links);
	free(g);
}
