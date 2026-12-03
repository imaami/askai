/** @file mcp_away.c
 *
 * Calls whose steps run on idle loops (mcp_away.h).
 */
#include <stdlib.h>

#include "dstr.h"
#include "mcp.h"
#include "mcp_away.h"
#include "mcp_slot.h"
#include "pipe.h"
#include "task.h"
#include "tool.h"

enum {
	/* bytes of output that a stand-in collects before it comes home */
	MCP_AWAY_SHARE = 1U << 20,
};

/* The stand-in of a call whose steps run on idle loops, from the first move
 * of the call to its drop. Home holds it, but for the time that it is on a
 * runner, which holds it alone then. Only home reads and writes sent: home
 * sets it before the task goes and clears it when the task is back.
 */
struct mcp_away {
	struct task             task;       /* first, as task_put() frees it */
	struct mcp_stage        stage;      /* the stand-in, stage.slot, in the
	                                       role ROLE_AWAY; of a stage, its
	                                       pipes are in and out */
	struct mcp_link         in;         /* the records that the stand-in of
	                                       a stage reads */
	struct mcp_link         out;        /* the records that it writes */
	struct tool_kind const *kind;       /* the kind of the call */
	void const             *config;     /* the configuration of its plugin */
	struct loop            *loop;       /* the loop of the stand-in's steps */
	struct handle           call;       /* the slot of the call at home */
	uint64_t                principal;  /* the user of the call */
	uint64_t                sent;       /* bool, home's: the stand-in is on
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
	return container_of(slot, struct mcp_away, stage.slot);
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
	struct mcp_slot *const s = &a->stage.slot;
	if (s->own && a->kind->drop)
		a->kind->drop(s);
	s->own = nullptr;
	mcp_slot_shut(s);
	dstr_cleanup(&s->answer);
	pipe_fini(&a->in.pipe);
	pipe_fini(&a->out.pipe);
	free(a);
}

/* Runs the kind's step() once with the stand-in of @p a on @p loop. Returns
 * true if the call is to come back: it has ended, asks for no step, waits
 * for a pipe or has collected MCP_AWAY_SHARE bytes of output. A kind's step
 * runs for about TASK_SLICE_NS, which is the slice of the task too.
 */
static bool
mcp_away_run (struct mcp_away *a,
              struct loop     *loop)
{
	a->loop = loop;
	a->again = false;
	a->kind->step(&a->stage.slot);
	return a->end || !a->again || dstr_len(&a->stage.slot.answer) >= MCP_AWAY_SHARE;
}

/* A slice of a call on its runner. */
static enum task_state
mcp_away_slice (struct task *task,
                struct loop *loop,
                uint64_t     until)
{
	(void)until;
	return mcp_away_run(container_of(task, struct mcp_away, task), loop) ? TASK_DONE
	                                                                       : TASK_MORE;
}

/* Ends the call in @p slot for the error @p e of its output: EFBIG tells
 * that the output is too long, and any other error fails the call.
 */
static void
mcp_away_fault (struct mcp_slot *slot,
                int              e)
{
	if (e == EFBIG)
		(void)mcp_slot_tell(slot, CSTR_VIEW("The output would be over 16 MiB."),
		                    TOOL_FAILED);
	else
		(void)mcp_slot_fail(slot, e);
}

/* The stand-in @p a of the call in @p slot is home: the call takes back
 * its own word, its input and its output, and its next step is queued if
 * the stand-in ended, asked for a step or waits for a pipe. That step ends
 * the call as the stand-in recorded it, or moves the call again, once the
 * records of a stage are traded (mcp_slot_stage_trade()). The text of an
 * end that tells stays with the stand-in until then.
 */
static void
mcp_away_home (struct mcp_slot *slot,
               struct mcp_away *a)
{
	struct mcp_slot *const s = &a->stage.slot;
	slot->own = s->own;
	s->own = nullptr;
	slot->io = s->io;
	s->io = nullptr;
	if (slot->role == ROLE_STAGE)
		container_of(slot, struct mcp_stage, slot)->taken = a->stage.taken;
	a->sent = false;
	/* The records that the call printed and has not written yet came back
	 * with its input, and follow the output of the stand-in. */
	if ((a->end == MCP_AWAY_RUNS || a->end == MCP_AWAY_FINISHED) && dstr_len(&s->answer)) {
		size_t taken = 0;
		int const e = mcp_slot_append(slot, cstr_view_dstr(&s->answer), 0, &taken);
		dstr_clear(&s->answer);
		if (e) {
			mcp_away_fault(slot, e);
			return;
		}
	}
	if (a->end || a->again || mcp_slot_stage_waits(&a->stage))
		(void)mcp_slot_ready(slot);
}

/* A call is back on its home loop @p loop, by the message @p msg of its
 * task. If the call is gone, its drop let go of the owner's reference, and
 * the drop of the runner's frees the stand-in.
 */
static void
mcp_away_back (struct loop *loop,
               struct msg  *msg)
{
	struct task *const task = container_of(msg, struct task, msg);
	struct mcp_away *const a = container_of(task, struct mcp_away, task);
	struct mcp_slot *const slot = mcp_slot_named(loop, a->call);
	if (slot)
		mcp_away_home(slot, a);
	else
		task_put(task, TASK_RUNNER);
}

/* Ends the call in @p slot as its stand-in @p a recorded it. Ending the
 * call can free the stand-in, so nothing reads it after.
 */
static void
mcp_away_close (struct mcp_slot *slot,
                struct mcp_away *a)
{
	enum mcp_away_end const end = a->end;
	a->end = MCP_AWAY_RUNS;
	if (end == MCP_AWAY_FAILED) {
		(void)mcp_slot_fail(slot, a->e);
	} else if (end == MCP_AWAY_FINISHED) {
		(void)mcp_slot_finish(slot, a->flags);
	} else {
		/* The text outlives a stand-in that the end frees. */
		struct dstr text = dstr_move(&a->stage.slot.answer);
		(void)mcp_slot_tell(slot, cstr_view_dstr(&text), a->flags);
		dstr_cleanup(&text);
	}
}

/* Returns the stand-in of the call in @p slot, which it creates at the first
 * move of the call: of a stage, with pipes of its own in place of the pipes
 * of the stage. Returns nullptr if memory runs out.
 */
static struct mcp_away *
mcp_away_create (struct mcp_slot *slot)
{
	struct mcp_away *const a = calloc(1, sizeof *a);
	if (!a)
		return nullptr;
	a->stage.slot = (struct mcp_slot){
		.answer = DSTR_INIT,
		.tool   = slot->tool,
		.role   = ROLE_AWAY,
	};
	if (slot->role == ROLE_STAGE) {
		struct mcp_stage const *const stage = container_of(slot, struct mcp_stage, slot);
		a->stage.in = stage->in ? &a->in : nullptr;
		a->stage.out = stage->out ? &a->out : nullptr;
	}
	a->kind = mcp_slot_kind(slot);
	a->config = mcp_slot_config(slot);
	a->principal = mcp_slot_principal(slot);
	slot->away = a;
	return a;
}

bool
mcp_away_move (struct mcp_slot *slot)
{
	if (!(mcp_slot_kind(slot)->flags & TOOL_AWAY))
		return false;
	struct mcp_away *const a = slot->away ? slot->away : mcp_away_create(slot);
	if (!a)
		return false;
	/* A wake of a pipe while the call is away waits for its return,
	 * which trades the records. */
	if (a->sent)
		return true;
	/* The records of a stage go to the next stage before the stage ends,
	 * unless it failed. */
	bool const failed = a->end == MCP_AWAY_FAILED ||
	                    (a->end == MCP_AWAY_TOLD && a->flags & TOOL_FAILED);
	int const e = failed || slot->role != ROLE_STAGE ? 0
	            : mcp_slot_stage_trade(slot, &a->stage);
	if (e) {
		if (e != EAGAIN)
			mcp_away_fault(slot, e);
		return true;
	}
	if (a->end) {
		mcp_away_close(slot, a);
		return true;
	}
	/* The output of the call at home does not change while it is away. */
	struct mcp_slot *const s = &a->stage.slot;
	a->room = TOOL_OUTPUT_MAX - dstr_len(&slot->answer);
	s->own = slot->own;
	slot->own = nullptr;
	s->io = slot->io;
	slot->io = nullptr;
	if (slot->role == ROLE_STAGE)
		a->stage.taken = container_of(slot, struct mcp_stage, slot)->taken;
	struct loop *const home = mcp_slot_loop(slot);
	if (!mcp_slot_name(slot, &a->call) && !mcp_slot_detach(s)) {
		task_init(&a->task, mcp_slot_tasks(slot), home, mcp_away_slice, mcp_away_back,
		          mcp_away_free);
		/* The runner can run the first step before task_submit_idle()
		 * returns, so nothing of the stand-in changes here after it. */
		a->sent = true;
		if (!task_submit_idle(&a->task, home))
			return true;
		a->sent = false;
	}
	/* No loop is idle: home runs the step of the stand-in, whose input
	 * goes on where it is. */
	(void)mcp_away_run(a, home);
	mcp_away_home(slot, a);
	return true;
}

void
mcp_away_drop (struct mcp_slot *slot)
{
	struct mcp_away *const a = slot->away;
	if (!a)
		return;
	slot->away = nullptr;
	if (a->sent)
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
