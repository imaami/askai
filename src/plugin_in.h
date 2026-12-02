/** @file plugin_in.h
 *
 * The argument input of a call of a plugin's tool: lines that each start
 * with an item, such as the output of the call before it in a pipeline.
 * The item of a line is its text from the first character that is no
 * space or tab up to the next space, tab or carriage return. A line
 * without such text has no item. A call reads the items in slices, one in
 * each step of the loop, so that the calls of other clients run between
 * the slices. The functions call only json-c and functions that askai
 * exports, so a plugin can use them.
 */
#ifndef ASKAI_SRC_PLUGIN_IN_H_
#define ASKAI_SRC_PLUGIN_IN_H_

#include <stddef.h>
#include <stdint.h>

#include "cstr_view.h"
#include "plugin_out.h"

struct json_object;

/** The nanoseconds of a slice after its first item, at most: TASK_SLICE_NS
 *  of src/task.h.
 */
enum { PLUGIN_IN_SLICE = 250000 };

/** The input of a call. It keeps a reference to the string of the argument
 *  input, which keeps the string after the call parks: askai frees the
 *  arguments with jb_reaper_add() (src/jb.h), which drops its own reference
 *  to a value that is no container.
 */
struct plugin_in {
	struct json_object *text;  /**< the string of the argument input */
	size_t              at;    /**< the bytes of the text that are read */
	uint64_t            line;  /**< the number of the line last read */
};

/** Returns the input @p text, a JSON string, with nothing read and a new
 *  reference to @p text. plugin_in_fini() drops the reference.
 */
extern struct plugin_in
plugin_in (struct json_object *text);

/** Drops the reference of @p in to its text. */
extern void
plugin_in_fini (struct plugin_in *in);

/**
 * Writes the result of the item @p item, from the line @p line of the
 * input, to the output of the call @p call. Returns 0, or an error number
 * after it ended the call as failed. The function can free @p call when
 * it ends the call, as the drop() of the call's kind does.
 */
typedef int plugin_in_fn (void             *call,
                          struct cstr_view  item,
                          uint64_t          line);

/**
 * Calls @p fn with @p call for the next items of @p in. The slice ends at
 * the end of the input, at an error of @p out, or after an item, when the
 * slice has read LOOP_STEP_PARSE bytes or PLUGIN_IN_SLICE nanoseconds have
 * passed. The bytes count as LOOP_PARSE work. At the end of the input, or
 * at an error of @p out, the function ends the call with plugin_out_end().
 * Returns true if the call goes on: the function has then queued the
 * step() of the call's kind with mcp_slot_ready(). Returns false if the
 * call has ended. @p in and @p out are then freed if @p call held them.
 */
extern bool
plugin_in_slice (struct plugin_in  *in,
                 struct plugin_out *out,
                 plugin_in_fn      *fn,
                 void              *call);

#endif /* ASKAI_SRC_PLUGIN_IN_H_ */
