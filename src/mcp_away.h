/** @file mcp_away.h
 *
 * Calls whose steps run on idle loops. Serving connections is what a
 * client loop does by default, and a loop that serves no connection and
 * runs no task is idle: it can run the steps of a call for another loop
 * (task_submit_idle() of src/task.h). A call of a kind with TOOL_AWAY
 * (src/tool.h) whose step is due goes to an idle loop, if one is, in
 * place of running the step on its own loop: mcp_slot_step() of
 * src/mcp.c calls mcp_away_move() before the step, so that no code of
 * the kind runs on the home loop as the call goes.
 *
 * On the runner, the call is a stand-in slot of the role ROLE_AWAY,
 * which has no request: the call's own word and its record input and
 * output move to it, and the kind's step() gets it. The call API works on
 * the stand-in alone there: its output collects in the stand-in, an end
 * of the call (mcp_slot_finish(), mcp_slot_tell(), mcp_slot_fail()) is
 * recorded, and mcp_slot_ready() asks for another step on the runner.
 * The call comes back to its home loop by message when it ends, when it
 * asks for no step, or when its output passes MCP_AWAY_SHARE bytes. Home
 * then takes back its own word, its input and its output, and ends the
 * call as the runner recorded it, or queues its next step, which can go
 * to an idle loop again.
 *
 * The stand-in is never the slot of the call: home keeps that slot, the
 * runner touches none of it, and the call comes back by the slot's handle.
 * If askai drops the call while it is away, the drop cancels the task,
 * the runner runs no more steps, and the stand-in, with the state of the
 * kind, is freed when it comes back, or with the task if the runner stops
 * first. Pipeline stages stay on their loop.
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

/** Moves the call in @p slot, whose step is due on its home loop, to an
 *  idle loop, if the kind of the call has TOOL_AWAY, the call is no stage
 *  of a pipeline and a loop is idle. Returns true if the call moved, and
 *  false if its step runs at home.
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
