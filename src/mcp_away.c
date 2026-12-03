/** @file mcp_away.c
 *
 * Calls whose steps run on idle loops (mcp_away.h).
 */
#include <stdlib.h>

#include "dstr.h"
#include "mcp.h"
#include "mcp_away.h"
#include "mcp_slot.h"
#include "task.h"
#include "tool.h"

enum {
	/* bytes of output that a stand-in collects before it comes home */
	MCP_AWAY_SHARE = 1U << 20,
};

/* The stand-in of a call whose steps run on idle loops, from the first move
 * of the call to its drop. Home holds it, but for the time that it is on a
 * runner, which holds it alone then. Only home reads and writes out: home
 * sets it before the task goes and clears it when the task is back.
 */
struct mcp_away {
	struct task             task;       /* first, as task_put() frees it */
	struct mcp_slot         slot;       /* the stand-in: ROLE_AWAY */
	struct tool_kind const *kind;       /* the kind of the call */
	void const             *config;     /* the configuration of its plugin */
	struct loop            *loop;       /* the loop of the stand-in's steps */
	struct handle           call;       /* the slot of the call at home */
	uint64_t                principal;  /* the user of the call */
	uint64_t                out;        /* bool, home's: the stand-in is on
	                                       a runner; widened over the
	                                       padding */
	size_t                  room;       /* bytes the output may grow by */
	int                     e;          /* the error of MCP_AWAY_FAILED */
	enum mcp_away_end       end;        /* how the stand-in ended */
	uint32_t                flags;      /* of MCP_AWAY_FINISHED and
	                                       MCP_AWAY_TOLD */
	uint32_t                again;      /* bool: the kind asked for
	                                       another step */
};

/* The stand-in record of the stand-in slot @p slot. */
static struct mcp_away *
mcp_away_of (struct mcp_slot const *slot)
{
	return container_of(slot, struct mcp_away, slot);
}

/* The free() of the task of a stand-in: lets the kind drop the state of the
 * call, which the stand-in holds while the call is away, and frees the
 * input and the output of the stand-in with it. It runs on the thread of
 * the last drop of the task: home's, or a runner's that stops.
 */
static void
mcp_away_free (struct task *task)
{
	struct mcp_away *const a = container_of(task, struct mcp_away, task);
	if (a->slot.own && a->kind->drop)
		a->kind->drop(&a->slot);
	a->slot.own = nullptr;
	mcp_slot_shut(&a->slot);
	dstr_cleanup(&a->slot.answer);
	free(a);
}

/* A slice of a call on its runner: the kind's step(), once, with the
 * stand-in. The call comes back once it has ended, asks for no step, or has
 * collected MCP_AWAY_SHARE bytes of output. A kind's step runs for about
 * TASK_SLICE_NS, which is the slice of the task too.
 */
static enum task_state
mcp_away_slice (struct task *task,
                struct loop *loop,
                uint64_t     until)
{
	(void)until;
	struct mcp_away *const a = container_of(task, struct mcp_away, task);
	a->loop = loop;
	a->again = false;
	a->kind->step(&a->slot);
	return a->end || !a->again ||
	       dstr_len(&a->slot.answer) >= MCP_AWAY_SHARE ? TASK_DONE : TASK_MORE;
}

/* A call is back on its home loop @p loop, by the message @p msg of its
 * task. If the call is gone, its drop let go of the owner's reference, and
 * the drop of the runner's frees the stand-in. Else home takes back the
 * call's own word and input, appends the output of the stand-in to the
 * call's, and ends the call as the runner recorded it, or queues its next
 * step. Ending the call can free the stand-in, so nothing reads it after.
 */
static void
mcp_away_back (struct loop *loop,
               struct msg  *msg)
{
	struct task *const task = container_of(msg, struct task, msg);
	struct mcp_away *const a = container_of(task, struct mcp_away, task);
	struct mcp_slot *const slot = mcp_slot_named(loop, a->call);
	if (!slot) {
		task_put(task, TASK_RUNNER);
		return;
	}
	slot->own = a->slot.own;
	a->slot.own = nullptr;
	slot->io = a->slot.io;
	a->slot.io = nullptr;
	enum mcp_away_end const end = a->end;
	uint32_t const flags = a->flags;
	bool const again = a->again;
	int const e = a->e;
	a->out = false;
	a->end = MCP_AWAY_RUNS;
	a->again = false;
	a->slot.flags = (struct flag16){};
	if (end == MCP_AWAY_FAILED) {
		(void)mcp_slot_fail(slot, e);
		return;
	}
	if (end == MCP_AWAY_TOLD) {
		/* The text outlives a stand-in that the end frees. */
		struct dstr text = dstr_move(&a->slot.answer);
		(void)mcp_slot_tell(slot, cstr_view_dstr(&text), flags);
		dstr_cleanup(&text);
		return;
	}
	/* The records that the call printed and has not written yet came back
	 * with its input, and follow the output of the stand-in. */
	size_t taken = 0;
	int const w = mcp_slot_append(slot, cstr_view_dstr(&a->slot.answer), 0, &taken);
	dstr_clear(&a->slot.answer);
	if (w == EFBIG)
		(void)mcp_slot_tell(slot, CSTR_VIEW("The output would be over 16 MiB."),
		                    TOOL_FAILED);
	else if (w)
		(void)mcp_slot_fail(slot, w);
	else if (end == MCP_AWAY_FINISHED)
		(void)mcp_slot_finish(slot, flags);
	else if (again)
		(void)mcp_slot_ready(slot);
}

bool
mcp_away_move (struct mcp_slot *slot)
{
	struct tool_kind const *const kind = mcp_slot_kind(slot);
	if (!(kind->flags & TOOL_AWAY) || slot->role == ROLE_STAGE)
		return false;
	struct mcp_away *a = slot->away;
	if (!a) {
		a = calloc(1, sizeof *a);
		if (!a)
			return false;
		a->slot = (struct mcp_slot){
			.answer = DSTR_INIT,
			.tool   = slot->tool,
			.role   = ROLE_AWAY,
		};
		a->kind = kind;
		a->config = mcp_slot_config(slot);
		a->principal = mcp_slot_principal(slot);
		slot->away = a;
	}
	if (mcp_slot_name(slot, &a->call) || mcp_slot_detach(slot))
		return false;
	/* The output of the call at home does not change while it is away. */
	a->room = TOOL_OUTPUT_MAX - dstr_len(&slot->answer);
	a->slot.own = slot->own;
	slot->own = nullptr;
	a->slot.io = slot->io;
	slot->io = nullptr;
	struct loop *const home = mcp_slot_loop(slot);
	task_init(&a->task, mcp_slot_tasks(slot), home, mcp_away_slice, mcp_away_back,
	          mcp_away_free);
	/* The runner can run the first step before task_submit_idle()
	 * returns, so nothing of the stand-in changes here after it. */
	a->out = true;
	if (!task_submit_idle(&a->task, home))
		return true;
	a->out = false;
	slot->own = a->slot.own;
	a->slot.own = nullptr;
	slot->io = a->slot.io;
	a->slot.io = nullptr;
	return false;
}

void
mcp_away_drop (struct mcp_slot *slot)
{
	struct mcp_away *const a = slot->away;
	if (!a)
		return;
	slot->away = nullptr;
	if (a->out)
		task_drop(&a->task);
	else
		mcp_away_free(&a->task);
}

size_t
mcp_away_room (struct mcp_slot const *slot)
{
	return mcp_away_of(slot)->room;
}

struct loop *
mcp_away_loop (struct mcp_slot const *slot)
{
	return mcp_away_of(slot)->loop;
}

void const *
mcp_away_config (struct mcp_slot const *slot)
{
	return mcp_away_of(slot)->config;
}

uint64_t
mcp_away_principal (struct mcp_slot const *slot)
{
	return mcp_away_of(slot)->principal;
}

void
mcp_away_again (struct mcp_slot *slot)
{
	mcp_away_of(slot)->again = true;
}

int
mcp_away_end (struct mcp_slot   *slot,
              enum mcp_away_end  end,
              uint32_t           flags,
              struct cstr_view   text,
              int                e)
{
	struct mcp_away *const a = mcp_away_of(slot);
	if (end == MCP_AWAY_TOLD) {
		dstr_clear(&slot->answer);
		if (text.len && !dstr_cat_n(&slot->answer, text.data, text.len))
			return ENOMEM;
	}
	a->end = end;
	a->flags = flags;
	a->e = e;
	mcp_slot_end(slot, end == MCP_AWAY_FAILED || flags & TOOL_FAILED ? FLAG_FAILED
	                                                                 : FLAG_COMPLETED);
	return 0;
}
