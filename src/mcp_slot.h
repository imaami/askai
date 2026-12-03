/** @file mcp_slot.h
 *
 * The slots of the tool calls that the MCP application of a client loop
 * runs (src/mcp.c), and the stages of a pipeline. A slot runs one call
 * at a time, and the call API of src/mcp.h works on slots. This header is
 * askai's own: a plugin sees a slot only through that API. src/mcp.c runs
 * the calls of the slots, and src/mcp_slot.c has the functions of a slot
 * that need nothing but the slot, the records that a call reads and
 * writes, and the stages of a pipeline.
 */
#ifndef ASKAI_SRC_MCP_SLOT_H_
#define ASKAI_SRC_MCP_SLOT_H_

#include <errno.h>
#include <stdint.h>

#include "buf.h"
#include "compat.h"
#include "dstr.h"
#include "flag.h"
#include "loop.h"
#include "loop_export.h"
#include "mcp.h"
#include "pipe.h"
#include "tool.h"
#include "util.h"

struct json_object;
struct mcp_away;
struct mcp_req;
struct mcp_slot_io;
struct mcp_stages;
struct member;
struct seen_read;
struct task_pool;
struct web_wait;

/* Whose a slot's call is, which says where its output goes. */
enum mcp_role : uint8_t {
	ROLE_OWN,    /* the request's own: the client's call, or the request's */
	ROLE_TURN,   /* one of a turn's calls, whose result a turn takes */
	ROLE_JOB,    /* a job a turn started in the background */
	ROLE_STAGE,  /* a stage of a pipeline (mcp_slot_stages()) */
	ROLE_AWAY,   /* the stand-in of a call whose step runs on another loop,
	                which has no request (src/mcp_away.h) */
};

/* A tool call that a request runs. It is the client's call or a call of a
 * turn. The answer of an ask call is in req->self too, and the git commands
 * that read the notes and the findings for the prompt of an ask call also
 * use req->self.
 *
 * slot->flags says how the call ended, in the range FLAG_HOW of src/flag.h.
 * The range is 0 until the call ends. A call ends when its output is all
 * in, when it fails, when it is cancelled, and when askai calls its kind's
 * drop(). The value is then FLAG_COMPLETED, FLAG_FAILED for a call that
 * failed, or FLAG_CANCELLED for a job that was cancelled. The functions of
 * the call API that would end or change a call do nothing for an ended
 * call.
 */
struct mcp_slot {
	struct loop_step     step;     /* the step that runs kind->step() */
	struct dstr          answer;   /* the output of the call. Its storage
	                                  is kept for reuse. */
	struct mcp_req      *req;      /* the request that runs the call */
	void                *own;      /* the call's own word (mcp_slot_own()).
	                                  The kind's drop() releases it. */
	void                *inst;     /* The instance of the tool's plugin for
	                                  the user of the request, or nullptr
	                                  if the plugin has no instances.
	                                  mcp_slot_start() sets it with
	                                  instance_table_get(), and
	                                  mcp_slot_drop() clears it with
	                                  instance_table_put(). */
	struct cstr_view     lent;     /* the output text if own holds it, such
	                                  as the page text of a man call */
	struct web_wait     *web;      /* the last HTTP request of the call, in
	                                  progress or answered, until the next
	                                  request or mcp_slot_drop() */
	struct extent        window;   /* the window of the output given to a
	                                  turn. Until the call ends, window.at
	                                  is the offset argument of the call
	                                  (mcp_slot_offset()). */
	uint64_t             at;       /* the offset of a replayed output in the
	                                  whole output, from the journal, or 0 */
	uint64_t             bytes;    /* bytes of the whole output */
	uint64_t             start;    /* loop_clock() when the call began */
	struct handle        call;     /* the handle that mcp_slot_name() makes
	                                  for the post that completes the call */
	struct json_object  *args;     /* the arguments of the call: of a turn's
	                                  call until its result is written, or
	                                  nullptr if they are no object; of a
	                                  job, a copy, for the jobs tool */
	struct mcp_slot     *of;       /* the job whose output it gives, if any */
	struct mcp_slot_io  *io;       /* the record input and output of the
	                                  call (src/mcp_slot.c), if it has
	                                  any */
	struct mcp_stages   *stages;   /* the stages of the pipeline that it
	                                  runs (mcp_slot_stages()), if any,
	                                  which mcp_slot_drop() frees */
	struct mcp_away     *away;     /* the stand-in that runs the call's
	                                  steps on idle loops, from its first
	                                  move to its drop (src/mcp_away.h) */
	struct seen_read    *read;     /* the lines of a file that its output
	                                  shows, for the ring of the calls
	                                  (mcp_slot_source()), if any */
	struct member const *shows;    /* the member whose notebook a notes
	                                  read or diff shows, or nullptr.
	                                  mcp_slot_done() puts it in the notice
	                                  and the journal and then clears it. */
	UTIL_TEXT(512)       note;     /* text appended to the tool output */
	uint8_t              tool;     /* the id of the tool, or TOOL_MAX */
	uint8_t              role;     /* enum mcp_role */
	struct flag16        flags;    /* FLAG_HOW, widened over the padding */
};

static_assert(TOOL_MAX <= UINT8_MAX, "TOOL_MAX must fit in slot->tool");

/* The bits of mcp_link::waits: the stage that waits for the pipe. */
enum : uint32_t {
	MCP_LINK_READER = 1U << 0,  /* the reader, for a record */
	MCP_LINK_WRITER = 1U << 1,  /* the writer, for room */
};

/* A pipe between two stages of a pipeline, or a pipe of the stand-in of a
 * stage whose steps run on another loop (src/mcp_away.h), which has no
 * writer or no reader: the loop of the pipeline moves records into it and
 * out of it (mcp_slot_stage_trade()).
 */
struct mcp_link {
	struct pipe      pipe;
	struct mcp_slot *writer;  /* the stage that writes the pipe */
	struct mcp_slot *reader;  /* the stage that reads it */
	/* The lines of the text output of the writer that are no records of
	 * the pipe yet, once the writer has ended (mcp_slot_link_feed()). */
	struct cstr_view rest;
	uint64_t         waits;   /* MCP_LINK_READER and MCP_LINK_WRITER;
	                             widened over the padding */
};

/* A stage of a pipeline: a call in a slot of its own. The stand-in of a
 * call whose steps run on another loop is a stage of no pipeline: if the
 * call is a stage, the pipes of the stand-in take the place of the pipes
 * of the stage on the other loop.
 */
struct mcp_stage {
	struct mcp_slot    slot;    /* the call, in the role ROLE_STAGE, or the
	                               stand-in, in the role ROLE_AWAY */
	struct loop_step   start;   /* the step that starts the call */
	struct mcp_stages *group;   /* the stages of the pipeline */
	struct mcp_link   *in;      /* the pipe that it reads, or nullptr */
	struct mcp_link   *out;     /* the pipe that it writes, or nullptr */
	uint64_t           taken;   /* the records of in that it took */
};

/** Returns true if @p mirror, the stand-in of a stage, waits for a record
 *  of the pipe that it reads or for room in the pipe that it writes.
 */
static inline bool
mcp_slot_stage_waits (struct mcp_stage const *mirror)
{
	return (mirror->in && mirror->in->waits) || (mirror->out && mirror->out->waits);
}

/** Records that the call in @p slot has ended and how: @p how is
 *  FLAG_COMPLETED, FLAG_FAILED or FLAG_CANCELLED. If the call ended before,
 *  the greater of the two values stays: a failure replaces an end without a
 *  failure, and a cancellation replaces both.
 */
static inline void
mcp_slot_end (struct mcp_slot *slot,
              uint16_t         how)
{
	if (how > flag_how(slot->flags))
		flag_put(&slot->flags, FLAG_HOW, how);
}

/** Returns 0 if the call in @p slot has not ended and no bit of @p flags is
 *  outside @p allowed, EFAULT if @p slot is nullptr, and EINVAL otherwise,
 *  as the call API checks its inputs (src/mcp.h).
 */
static inline int
mcp_slot_live (struct mcp_slot const *slot,
               uint32_t               flags,
               uint32_t               allowed)
{
	return !slot ? EFAULT : flag_how(slot->flags) || flags & ~allowed ? EINVAL : 0;
}

/** Returns the output of the call in @p slot: the output of the job whose
 *  output it gives, if any; else what it lends, if anything; else what it
 *  read or built.
 */
static inline struct cstr_view
mcp_slot_output (struct mcp_slot const *slot)
{
	while (slot->of)
		slot = slot->of;
	return slot->lent.data ? slot->lent : cstr_view_dstr(&slot->answer);
}

/** Returns an empty slot of the request @p req for a call in the role
 *  @p role, with no call yet (src/mcp.c).
 */
extern struct mcp_slot
mcp_slot (struct mcp_req *req,
          enum mcp_role   role);

/** Starts the call of @p slot with the arguments @p args (src/mcp.c). */
extern void
mcp_slot_start (struct mcp_slot    *slot,
                struct json_object *args);

/** Releases what the call in @p slot holds, as mcp_slot_drop() of
 *  src/mcp.c does, but not its stages (src/mcp.c).
 */
extern void
mcp_slot_release (struct mcp_slot *slot);

/** Takes the string @p input, the argument input of the call in @p slot,
 *  as the input of the records that the call reads (mcp_slot_records()).
 *  mcp_slot_start() calls it for a tool whose definition lists input.
 *  Returns 0 or ENOMEM.
 */
extern int
mcp_slot_open (struct mcp_slot    *slot,
               struct json_object *input);

/** Frees the record input and output of the call in @p slot.
 *  mcp_slot_release() calls it.
 */
extern void
mcp_slot_shut (struct mcp_slot *slot);

/** Returns the kind of the tool of the call in @p slot (src/mcp.c). */
extern struct tool_kind const *
mcp_slot_kind (struct mcp_slot const *slot);

/** Returns the pool of the tasks of the client loops, of the request of the
 *  call in @p slot (src/mcp.c).
 */
extern struct task_pool *
mcp_slot_tasks (struct mcp_slot const *slot);

/** Makes the input of the call in @p slot its own: copies the string of
 *  its argument input and lets go of the string, whose reference count no
 *  other thread may change, so that another loop can read and free the
 *  input (src/mcp_away.h). Returns 0 or ENOMEM.
 */
extern int
mcp_slot_detach (struct mcp_slot *slot);

/** Writes the records that mcp_slot_emit() printed for the call in @p slot
 *  and has not written yet to its output, with mcp_slot_append(). Returns
 *  0, or the error of mcp_slot_append().
 */
extern int
mcp_slot_flush (struct mcp_slot *slot);

/** Appends @p text to the output of the call in @p slot, as mcp_slot_write()
 *  of src/mcp.h does after mcp_slot_flush() (src/mcp.c).
 */
extern int
mcp_slot_append (struct mcp_slot  *slot,
                 struct cstr_view  text,
                 uint32_t          flags,
                 size_t           *taken);

/** Handles the end of the call in @p slot, a stage of a pipeline: its text
 *  output goes to the pipe that it writes as records of its lines, and the
 *  pipe ends. A stage that fails ends the other stages, and a stage that
 *  ends before its input ends the stages before it. The step() of the
 *  call of the pipeline runs when a stage has failed or the last stage has
 *  ended (mcp_slot_staged()).
 */
extern void
mcp_slot_stage_end (struct mcp_slot *slot);

/** On the loop of the pipeline of the stage in @p slot, whose stand-in
 *  @p mirror is on that loop too (src/mcp_away.h): moves the records that
 *  the stand-in wrote into the pipe that the stage writes, unless that pipe
 *  is full, and the records of the pipe that the stage reads behind those
 *  that the stand-in has not read, unless the stand-in has ended. Wakes
 *  the other stage of a pipe if it waits. Returns 0, EAGAIN if the
 *  stand-in has records to deliver or waits for records that have not
 *  come, and the stage then waits for the other stage, which queues the
 *  step of the stage; or the error of a pipe: EFBIG or ENOMEM.
 */
extern int
mcp_slot_stage_trade (struct mcp_slot  *slot,
                      struct mcp_stage *mirror);

/** Drops the stages of the pipeline that the call in @p slot runs, if any,
 *  and frees their slots, arguments, outputs and pipes. mcp_slot_drop()
 *  calls it after the kind of the call has let go of what it lent.
 */
extern void
mcp_slot_stages_free (struct mcp_slot *slot);

#endif /* ASKAI_SRC_MCP_SLOT_H_ */
