/** @file mcp_away.h
 *
 * Calls whose steps run on idle loops. Serving connections is what a
 * client loop does by default, and a loop that serves no connection and
 * runs no task is idle: it can run the steps of a call for another loop
 * (task_submit_idle() of src/task.h). The steps of a call of a kind with
 * TOOL_AWAY (src/tool.h) run on a stand-in of the call, a slot of the role
 * ROLE_AWAY, which has no request: mcp_slot_step() of src/mcp.c calls
 * mcp_away_move() in place of the step. The stand-in goes to an idle
 * loop, if one is, so that no code of the kind runs on the home loop as
 * it goes, and else home runs the step of the stand-in.
 *
 * The call's own word and its record input and output move to the
 * stand-in, and the kind's step() gets it. The call API works on the
 * stand-in alone: its output collects in the stand-in, an end of the call
 * (mcp_slot_finish(), mcp_slot_tell(), mcp_slot_fail()) is recorded, and
 * mcp_slot_ready() asks for another step on the runner. The stand-in
 * comes back to its home loop by message when it ends, when it asks for
 * no step, when it waits for a pipe, or when its output passes
 * MCP_AWAY_SHARE bytes. Home then takes back the own word, the input and
 * the output, and queues the next step of the call, which ends the call
 * as the stand-in recorded it, or moves the call again.
 *
 * The stand-in of a stage of a pipeline reads and writes pipes of its
 * own. The pipes between the stages stay on the loop of the pipeline: the
 * step of the stage at home moves the records of the stand-in into the
 * pipe of the next stage and the records of the pipe of the stage into the
 * stand-in, and the stage waits as a stage at home does if the pipe of the
 * next stage is full, or if the stand-in waits for records that have not
 * come (mcp_slot_stage_trade() of src/mcp_slot.h). The records of a
 * stand-in that ended go into the pipe before the stage ends, unless it
 * failed.
 *
 * The stand-in is never the slot of the call: home keeps that slot, the
 * runner touches none of it, and the call comes back by the slot's handle.
 * If askai drops the call while it is away, the drop cancels the task,
 * the runner runs no more steps, and the stand-in, with the state of the
 * kind, is freed when it comes back, or with the task if the runner stops
 * first.
 */
#ifndef ASKAI_SRC_MCP_AWAY_H_
#define ASKAI_SRC_MCP_AWAY_H_

#include <stddef.h>
#include <stdint.h>

#include "cstr_view.h"

struct loop;
struct mcp_slot;

/** How the stand-in of a call ended on its runner. */
enum mcp_away_end : uint32_t {
	MCP_AWAY_RUNS,      /**< it has not ended */
	MCP_AWAY_FINISHED,  /**< mcp_slot_finish() */
	MCP_AWAY_TOLD,      /**< mcp_slot_tell(), with the text as output */
	MCP_AWAY_FAILED,    /**< mcp_slot_fail() */
};

/** Takes the step of the call in @p slot, which is due on its home loop, if
 *  the kind of the call has TOOL_AWAY: ends the call as its stand-in
 *  recorded it, or moves the call to an idle loop, if a loop is idle, and
 *  else runs the step of the stand-in. Returns false if the step is to run
 *  on the slot: the kind has no TOOL_AWAY, or memory ran out for the
 *  stand-in.
 */
extern bool
mcp_away_move (struct mcp_slot *slot);

/** Lets go of the stand-in of the call in @p slot, if it has one, as askai
 *  drops the call: cancels the steps of a call that is away, whose
 *  stand-in is freed when it comes back, and frees the stand-in of a call
 *  that is home.
 */
extern void
mcp_away_drop (struct mcp_slot *slot);

/** Returns the bytes that the output of the stand-in @p slot may still
 *  grow by, so that the output of the whole call stays within
 *  TOOL_OUTPUT_MAX.
 */
extern size_t
mcp_away_room (struct mcp_slot const *slot);

/** Returns the loop that runs the steps of the stand-in @p slot. */
extern struct loop *
mcp_away_loop (struct mcp_slot const *slot);

/** Returns the configuration of the plugin of the stand-in @p slot. */
extern void const *
mcp_away_config (struct mcp_slot const *slot);

/** Returns the principal of the user of the stand-in @p slot. */
extern uint64_t
mcp_away_principal (struct mcp_slot const *slot);

/** The kind asks for another step of the stand-in @p slot. */
extern void
mcp_away_again (struct mcp_slot *slot);

/** Records that the call of the stand-in @p slot ended as @p end, with the
 *  flags @p flags of mcp_slot_finish() or mcp_slot_tell(), the text
 *  @p text of mcp_slot_tell() or the error @p e of mcp_slot_fail(). Home
 *  ends the call so once it is back. Returns 0 or ENOMEM.
 */
extern int
mcp_away_end (struct mcp_slot   *slot,
              enum mcp_away_end  end,
              uint32_t           flags,
              struct cstr_view   text,
              int                e);

#endif /* ASKAI_SRC_MCP_AWAY_H_ */
