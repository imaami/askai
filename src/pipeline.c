/** @file pipeline.c
 *
 * The tool pipeline (pipeline.h).
 */
#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>

#include <json-c/json.h>

#include "compat.h"
#include "jb.h"
#include "mcp.h"
#include "pipeline.h"
#include "plugin.h"
#include "xlist.h"

enum {
	PIPELINE_CALLS = 8,  /* calls of a pipeline, at most */
};

/* The arguments of the tool: X(ID, name). */
#define PIPELINE_ARG_LIST(X) \
        X(CALLS,  "calls")   \
        X(INPUT,  "input")   \
        X(OFFSET, "offset")

#define PIPELINE_ARG_ENUM(id, ...) PIPELINE_ARG_##id,
enum pipeline_arg : uint8_t {
	PIPELINE_ARG_LIST(PIPELINE_ARG_ENUM) PIPELINE_ARGS
};
#undef PIPELINE_ARG_ENUM

static struct cstr_view const pipeline_arg_names[] = {
	PIPELINE_ARG_LIST(XL_VIEW)
};

/* A call of pipeline after its start: the tools of its calls, for the
 * text of a failure.
 */
struct pipeline {
	uint32_t tools[PIPELINE_CALLS];
};

/* Returns a copy of the arguments of the call @p call, an element of the
 * argument calls, with @p input as its argument input if @p input is not
 * nullptr. The function takes the reference @p input. Returns nullptr if
 * memory runs out.
 */
static struct json_object *
pipeline_arguments (struct json_object *call,
                    struct json_object *input)
{
	struct json_object *const from = jb_get(call, "arguments");
	struct json_object *args = nullptr;
	if (from ? json_object_deep_copy(from, &args, nullptr) : !(args = json_object_new_object()))
		args = nullptr;
	return input ? jb_set_or_free(args, "input", input) : args;
}

/* The step() of the kind: the end of the pipeline of the call in @p slot. */
static void
pipeline_step (struct mcp_slot *slot)
{
	void **own = mcp_slot_own(slot);
	struct pipeline const *const p = own ? *own : nullptr;
	size_t k = 0;
	struct cstr_view output;
	int const e = p ? mcp_slot_staged(slot, &k, &output) : ENOENT;
	if (e == EINPROGRESS || e == ENOENT)
		return;
	if (e) {
		mcp_slot_tellf(slot, TOOL_FAILED, "Call %zu (%s) failed: %.*s", k + 1,
		               mcp_slot_tool_name(slot, p->tools[k]), (int)output.len, output.data);
		return;
	}
	mcp_slot_lend(slot, output);
	(void)mcp_slot_finish(slot, 0);
}

/* The drop() of the kind: frees the pipeline of the call of @p slot. */
static void
pipeline_drop (struct mcp_slot *slot)
{
	void **own = mcp_slot_own(slot);
	if (!own || !*own)
		return;
	free(*own);
	*own = nullptr;
}

/* Checks the call @p call, the element @p k of the argument calls, from
 * 0, of a pipeline in @p slot. @p input tells if the call gets input.
 * Stores the id of its tool in @p *tool and returns 0, or ends the call of
 * @p slot with a refusal and returns EINVAL.
 */
static int
pipeline_check (struct mcp_slot    *slot,
                struct json_object *call,
                size_t              k,
                bool                input,
                uint32_t           *tool)
{
	static struct cstr_view const keys[] = {
		CSTR_VIEW_INIT("tool"), CSTR_VIEW_INIT("arguments")
	};
	struct json_object *of[array_size(keys)] = {};
	uint64_t seen = 0;
	struct cstr_view other = {};
	if (!json_object_is_type(call, json_type_object) ||
	    jb_args(call, keys, array_size(keys), UINT64_MAX, of, &seen, &other) ||
	    !json_object_is_type(of[0], json_type_string) ||
	    (of[1] && !json_object_is_type(of[1], json_type_object))) {
		mcp_slot_tellf(slot, TOOL_FAILED, "Call %zu must be an object with the member tool, "
		               "a string, and the member arguments, an object, if the call has "
		               "arguments.", k + 1);
		return EINVAL;
	}
	struct cstr_view const name = jb_view(of[0]);
	bool takes = false;
	if (mcp_slot_stage_tool(slot, name, tool, &takes)) {
		mcp_slot_tellf(slot, TOOL_FAILED, "Call %zu: %.*s is no tool of a plugin that you "
		               "may call.", k + 1, (int)name.len, name.data);
		return EINVAL;
	}
	if (input && !takes) {
		mcp_slot_tellf(slot, TOOL_FAILED, "Call %zu: %.*s takes no argument input, so it "
		               "cannot get %s.", k + 1, (int)name.len, name.data,
		               k ? "the output of the call before" : "the input of the pipeline");
		return EINVAL;
	}
	/* The test is for the key, so that a member whose value is null counts
	 * too: json-c stores null as nullptr, which jb_get() also returns for a
	 * missing member. */
	for (size_t i = 0; i < 2; ++i) {
		char const *const key = i ? "offset" : "input";
		if (json_object_object_get_ex(of[1], key, nullptr)) {
			mcp_slot_tellf(slot, TOOL_FAILED, "The arguments of call %zu contain %s, which "
			               "the pipeline sets.", k + 1, key);
			return EINVAL;
		}
	}
	return 0;
}

/* Starts a call of pipeline in @p slot with the arguments @p args: checks
 * every call of the pipeline, and starts the first.
 */
static void
pipeline_start (struct mcp_slot    *slot,
                struct json_object *args)
{
	static_assert(PIPELINE_CALLS == 8, "the text");
	if (!slot)
		return;
	struct json_object *of[PIPELINE_ARGS] = {};
	uint64_t seen = 0;
	struct cstr_view other = {};
	int const refusal = jb_args(args, pipeline_arg_names, PIPELINE_ARGS, UINT64_MAX, of, &seen,
	                            &other);
	if (refusal) {
		mcp_slot_tellf(slot, TOOL_FAILED, refusal == ENODATA ? JB_NULL_TEXT
		               : "%.*s is not an argument of the tool.", (int)other.len, other.data);
		return;
	}
	struct json_object *const calls = of[PIPELINE_ARG_CALLS];
	struct json_object *const input = of[PIPELINE_ARG_INPUT];
	size_t const n = jb_len(calls);
	if (n < 2 || n > PIPELINE_CALLS) {
		mcp_slot_tell(slot, CSTR_VIEW("The calls argument must be an array of 2 to 8 calls."),
		              TOOL_FAILED);
		return;
	}
	struct pipeline p = {};
	for (size_t k = 0; k < n; ++k)
		if (pipeline_check(slot, json_object_array_get_idx(calls, k), k, k || input,
		                   &p.tools[k]))
			return;
	if (mcp_slot_offset(slot, args))
		return;
	/* The input of the pipeline is a string that no container holds once
	 * the arguments are freed, so the first call can share it. */
	struct json_object *stages[PIPELINE_CALLS] = {};
	bool full = true;
	for (size_t k = 0; k < n; ++k) {
		stages[k] = pipeline_arguments(json_object_array_get_idx(calls, k),
		                               !k && input ? json_object_get(input) : nullptr);
		full = full && stages[k];
	}
	struct pipeline *const own = full ? malloc(sizeof *own) : nullptr;
	if (!own) {
		for (size_t k = 0; k < n; ++k)
			json_object_put(stages[k]);
		mcp_slot_fail(slot, ENOMEM);
		return;
	}
	*own = p;
	*mcp_slot_own(slot) = own;
	int const e = mcp_slot_stages(slot, p.tools, stages, n);
	if (e)
		mcp_slot_fail(slot, e);
	else
		(void)mcp_slot_park(slot);
}

/* Returns the definition of pipeline as a new reference, or nullptr if
 * json-c cannot allocate memory.
 */
static struct json_object *
pipeline_definition (void const *service)
{
	(void)service;
	return json_tokener_parse(
		"{\"name\":\"pipeline\",\"title\":\"Pipeline\","
		"\"description\":\"Run calls of the tools of plugins as a pipeline, as a shell "
		"pipes commands: the calls run together, and each call after the first reads the "
		"records of the call before through a pipe, such as the sequences of debruijn for "
		"bfft, with numbers as they are. A call that writes text gives the records of its "
		"lines when it ends. The output is the output of the last call. A call that "
		"fails ends the pipeline with its text. Every tool must be a tool of a plugin "
		"that you may call, and a call that reads the call before must take input.\","
		"\"inputSchema\":{\"type\":\"object\",\"properties\":{"
		"\"calls\":{\"type\":\"array\",\"minItems\":2,\"maxItems\":8,\"items\":{"
		"\"type\":\"object\",\"properties\":{"
		"\"tool\":{\"type\":\"string\",\"description\":\"The name of the tool.\"},"
		"\"arguments\":{\"type\":\"object\",\"description\":\"The arguments for the "
		"tool, as in a direct call, without input and offset.\"}},"
		"\"required\":[\"tool\"],\"additionalProperties\":false},"
		"\"description\":\"The calls, in order.\"},"
		"\"input\":{\"type\":\"string\",\"description\":\"The input of the first call.\"},"
		"\"offset\":{\"type\":\"integer\",\"minimum\":0,\"description\":\""
		TOOL_OFFSET_ABOUT "\"}},"
		"\"required\":[\"calls\"],\"additionalProperties\":false}}");
}

struct plugin const pipeline_plugin = {
	.tools = {
		{
			.definition = pipeline_definition,
			.start      = pipeline_start,
			.step       = pipeline_step,
			.drop       = pipeline_drop,
			.flags      = TOOL_LENT | TOOL_PAGED | TOOL_DETACH,
		},
	},
};
