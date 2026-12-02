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

/* A call of pipeline after its start. */
struct pipeline {
	struct json_object *calls;                   /* a copy of the argument
	                                                calls */
	uint32_t            tools[PIPELINE_CALLS];   /* the tool of each call */
	uint32_t            n;                       /* the calls */
	uint32_t            next;                    /* the calls started */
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

/* Starts the next call of the pipeline @p p of the call in @p slot, with
 * @p input as its argument input, of which it takes the reference. Ends the
 * call as mcp_slot_fail() does if memory runs out.
 */
static void
pipeline_next (struct mcp_slot    *slot,
               struct pipeline    *p,
               struct json_object *input)
{
	struct json_object *const args =
		pipeline_arguments(json_object_array_get_idx(p->calls, p->next), input);
	int const e = args ? mcp_slot_nested_start(slot, p->tools[p->next], args) : ENOMEM;
	++p->next;
	if (e)
		mcp_slot_fail(slot, e);
}

/* The step() of the kind: the end of a call of the pipeline in @p slot. */
static void
pipeline_step (struct mcp_slot *slot)
{
	void **own = mcp_slot_own(slot);
	struct pipeline *const p = own ? *own : nullptr;
	struct cstr_view output;
	int const e = p ? mcp_slot_nested_output(slot, &output) : ENOENT;
	if (e == EINPROGRESS || e == ENOENT)
		return;
	if (e) {
		mcp_slot_tellf(slot, TOOL_FAILED, "Call %" PRIu32 " (%s) failed: %.*s", p->next,
		               mcp_slot_tool_name(slot, p->tools[p->next - 1]), (int)output.len,
		               output.data);
		return;
	}
	if (p->next == p->n) {
		mcp_slot_lend(slot, output);
		(void)mcp_slot_finish(slot, 0);
		return;
	}
	/* The output of the call is the input of the next. */
	struct json_object *const input = json_object_new_string_len(output.data, (int)output.len);
	(void)loop_work(mcp_slot_loop(slot), LOOP_COPY, output.len);
	if (!input) {
		mcp_slot_fail(slot, ENOMEM);
		return;
	}
	pipeline_next(slot, p, input);
}

/* The drop() of the kind: frees the pipeline of the call of @p slot. */
static void
pipeline_drop (struct mcp_slot *slot)
{
	void **own = mcp_slot_own(slot);
	if (!own || !*own)
		return;
	struct pipeline *p = *own;
	json_object_put(p->calls);
	free(p);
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
	if (mcp_slot_nested_tool(slot, name, tool, &takes)) {
		mcp_slot_tellf(slot, TOOL_FAILED, "Call %zu: %.*s is no tool of a plugin that you "
		               "may call.", k + 1, (int)name.len, name.data);
		return EINVAL;
	}
	if (input && !takes) {
		mcp_slot_tellf(slot, TOOL_FAILED, "Call %zu: %.*s takes no argument input, so it "
		               "cannot get the output of the call before.", k + 1,
		               (int)name.len, name.data);
		return EINVAL;
	}
	for (size_t i = 0; i < 2; ++i) {
		char const *const key = i ? "offset" : "input";
		if (jb_get(of[1], key)) {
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
	if (jb_args(args, pipeline_arg_names, PIPELINE_ARGS, UINT64_MAX, of, &seen, &other)) {
		mcp_slot_tellf(slot, TOOL_FAILED, "%.*s is not an argument of the tool.",
		               (int)other.len, other.data);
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
	if (input && !json_object_is_type(input, json_type_string)) {
		mcp_slot_tell(slot, CSTR_VIEW("The input argument must be a string."), TOOL_FAILED);
		return;
	}
	struct pipeline p = { .n = (uint32_t)n };
	for (size_t k = 0; k < n; ++k)
		if (pipeline_check(slot, json_object_array_get_idx(calls, k), k, k || input,
		                   &p.tools[k]))
			return;
	if (mcp_slot_offset(slot, args))
		return;
	struct pipeline *const own = malloc(sizeof *own);
	if (!own || json_object_deep_copy(calls, &p.calls, nullptr)) {
		free(own);
		mcp_slot_fail(slot, ENOMEM);
		return;
	}
	*own = p;
	*mcp_slot_own(slot) = own;
	/* The input of the pipeline is a string that no container holds once
	 * the arguments are freed, so the first call can share it. */
	pipeline_next(slot, own, input ? json_object_get(input) : nullptr);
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
		"\"description\":\"Run calls of the tools of plugins in order. Each call after "
		"the first gets the output of the call before as its argument input: lines that "
		"each start with an item, such as the sequences that debruijn prints for bfft. "
		"The output is the output of the last call. A call that fails ends the pipeline "
		"with its text. Every tool must be a tool of a plugin that you may call, and a "
		"call that gets input must take input.\","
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
