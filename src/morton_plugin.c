/* morton_plugin.c - a plugin with one tool, morton, that computes the
 * Morton code of two whole numbers of any size and the inverse
 * (src/morton.h): interleave and deinterleave.
 *
 * The output of a call is records, one for each result (src/pipe.h): one
 * number field for interleave, and two, x and y, for deinterleave. askai
 * prints a record as a line, each number in the base of the argument
 * base, 16 by default, after the prefix of the base in the bases 2, 8 and
 * 16, and in a pipeline, the next call reads the numbers themselves.
 *
 * The numbers of a call are the arguments x and y, or n, JSON integers or
 * strings that numeral_read() reads without a sign (src/numeral.h), or the
 * first fields of the records of the input of the call
 * (mcp_slot_records()): the lines of the argument input, or the records of
 * the call before in a pipeline (mcp_slot_piped()). A call reads the
 * numbers into a buffer that grows to the largest numbers of the call and
 * stays until the call ends.
 *
 * The plugin defines no options and creates no instances. check_morton
 * (tests/askai.py) runs it.
 */
#include <errno.h>
#include <inttypes.h>
#include <stdbit.h>
#include <stdlib.h>

#include <json-c/json.h>

#include "compat.h"
#include "jb.h"
#include "morton.h"
#include "numeral.h"
#include "pipe.h"
#include "plugin.h"
#include "xlist.h"

PLUGIN_MANIFEST(.name = "morton", .tools = { "morton" });

enum {
	MORTON_PLUGIN_ROOM = 64,  /* the limbs of the buffer of a call at the start */
};

/* The arguments of the tool: X(ID, name). x is the number of the even bits
 * of a code, and y the number of the odd bits. */
#define MORTON_PLUGIN_ARG_LIST(X) \
        X(ACTION, "action")       \
        X(EVEN,   "x")            \
        X(ODD,    "y")            \
        X(N,      "n")            \
        X(INPUT,  "input")        \
        X(BASE,   "base")         \
        X(OFFSET, "offset")

#define MORTON_PLUGIN_ARG_ENUM(id, ...) MORTON_PLUGIN_ARG_##id,
enum morton_plugin_arg : uint8_t {
	MORTON_PLUGIN_ARG_LIST(MORTON_PLUGIN_ARG_ENUM) MORTON_PLUGIN_ARGS
};
#undef MORTON_PLUGIN_ARG_ENUM

static struct cstr_view const morton_plugin_arg_names[] = {
	MORTON_PLUGIN_ARG_LIST(XL_VIEW)
};

/* The bit of the argument @p id in a set of arguments. */
#define A(id) (UINT64_C(1) << MORTON_PLUGIN_ARG_##id)

/* The arguments that a call can contain besides its numbers or input. */
static uint64_t const morton_plugin_extra = A(BASE) | A(OFFSET);

/* The actions of the tool: X(ID, name, function, numbers), where numbers
 * is the set of the arguments of the numbers of a call without input. */
#define MORTON_PLUGIN_ACTION_LIST(X)                                                  \
        X(INTERLEAVE,   "interleave",   morton_plugin_interleave,   A(EVEN) | A(ODD)) \
        X(DEINTERLEAVE, "deinterleave", morton_plugin_deinterleave, A(N))

#define MORTON_PLUGIN_ACTION_ENUM(id, ...) MORTON_PLUGIN_##id,
enum morton_plugin_action : uint8_t {
	MORTON_PLUGIN_ACTION_LIST(MORTON_PLUGIN_ACTION_ENUM) MORTON_PLUGIN_ACTIONS
};
#undef MORTON_PLUGIN_ACTION_ENUM

static struct cstr_view const morton_plugin_action_names[] = {
	MORTON_PLUGIN_ACTION_LIST(XL_VIEW)
};

#define MORTON_PLUGIN_ACTION_NUMBERS(id, name, fn, numbers) numbers,
static uint64_t const morton_plugin_numbers[] = {
	MORTON_PLUGIN_ACTION_LIST(MORTON_PLUGIN_ACTION_NUMBERS)
};
#undef MORTON_PLUGIN_ACTION_NUMBERS

/* A call: its slot, its buffer and the form of its output. */
struct morton_plugin_call {
	struct mcp_slot *slot;
	uint64_t        *limbs;   /* cap limbs: the numbers that the call reads,
	                             then the numbers of the result */
	size_t           cap;
	uint32_t         base;    /* the base of an output field, with
	                             PIPE_PREFIX in the bases 2, 8 and 16 */
	uint32_t         action;  /* enum morton_plugin_action */
};

/* The refusal of a number that numeral_read() refuses in the base 0 with
 * bits 0: text that is no number, or a number with a sign. */
static char const morton_plugin_whole[] =
	"must be a whole number without a sign: hexadecimal after 0x, binary after 0b, "
	"octal after 0, else decimal.";

/* Returns the limbs that the number of the field @p f takes at most. */
static size_t
morton_plugin_limbs (struct pipe_field const *f)
{
	return f->base ? f->len : numeral_limbs(cstr_view_n(f->text, f->len));
}

/* Makes room for @p limbs limbs in the buffer of the call @p c, at least
 * twice the room before. Returns 0 or ENOMEM.
 */
static int
morton_plugin_room (struct morton_plugin_call *c,
                    size_t                     limbs)
{
	if (limbs <= c->cap)
		return 0;
	size_t const cap = limbs > 2 * c->cap ? limbs : 2 * c->cap;
	uint64_t *const p = realloc(c->limbs, cap * sizeof *p);
	if (!p)
		return ENOMEM;
	c->limbs = p;
	c->cap = cap;
	return 0;
}

/* Reads the field @p f as a number into the @p len limbs at @p n, with
 * zeros above the number. A refusal names the number @p which of the line
 * @p line of input, or the argument @p which for @p line 0. Returns 0,
 * EINVAL after the refusal, or the error of numeral_read().
 */
static int
morton_plugin_read (struct morton_plugin_call *c,
                    struct pipe_field const   *f,
                    uint64_t                  *n,
                    size_t                     len,
                    char const                *which,
                    uint64_t                   line)
{
	size_t used = 0;
	int const e = pipe_field_number(f, n, len, &used, 0);
	if (e != EINVAL && e != EDOM)
		return e;
	if (line)
		mcp_slot_tellf(c->slot, TOOL_FAILED, "The %s of line %" PRIu64 " of input %s",
		               which, line, morton_plugin_whole);
	else
		mcp_slot_tellf(c->slot, TOOL_FAILED, "The %s argument %s", which, morton_plugin_whole);
	return EINVAL;
}

/* Returns a field of the number of the @p len limbs at @p n, without the
 * zero limbs at the top, in the base of the call @p c, then @p sep.
 */
static struct pipe_field
morton_plugin_number (struct morton_plugin_call const *c,
                      uint64_t const                  *n,
                      size_t                           len,
                      uint16_t                         sep)
{
	while (len && !n[len - 1])
		--len;
	return pipe_number(n, len, (uint16_t)c->base, 0, sep);
}

/* The mcp_record_fn of interleave: the code of x and y, the numbers of the
 * first two of the @p n fields at @p fields, of the line @p line of input,
 * or of the arguments for @p line 0.
 */
static int
morton_plugin_interleave (void                    *call,
                          struct pipe_field const *fields,
                          size_t                   n,
                          uint64_t                 line)
{
	struct morton_plugin_call *const c = call;
	if (n < 2) {
		mcp_slot_tellf(c->slot, TOOL_FAILED, "Line %" PRIu64 " of input must start with two "
		               "numbers, x and y.", line);
		return EINVAL;
	}
	size_t const lx = morton_plugin_limbs(&fields[0]);
	size_t const ly = morton_plugin_limbs(&fields[1]);
	size_t const len = lx > ly ? lx : ly;
	int e = morton_plugin_room(c, 4 * len);
	if (e)
		return e;
	/* x and y take len limbs each, and the code 2 * len after them. */
	for (size_t i = 0; i < 2; ++i) {
		e = morton_plugin_read(c, &fields[i], c->limbs + i * len, len,
		                       morton_plugin_arg_names[MORTON_PLUGIN_ARG_EVEN + i].data, line);
		if (e)
			return e;
	}
	morton_interleave(c->limbs + 2 * len, c->limbs, c->limbs + len, len);
	struct pipe_field const out = morton_plugin_number(c, c->limbs + 2 * len, 2 * len, 0);
	return mcp_slot_emit(c->slot, &out, 1);
}

/* The mcp_record_fn of deinterleave: x and y of the code n, the number of
 * the first of the fields at @p fields, of the line @p line of input, or
 * of the argument n for @p line 0.
 */
static int
morton_plugin_deinterleave (void                    *call,
                            struct pipe_field const *fields,
                            size_t                   n,
                            uint64_t                 line)
{
	(void)n;
	struct morton_plugin_call *const c = call;
	size_t const half = (morton_plugin_limbs(&fields[0]) + 1) / 2;
	int e = morton_plugin_room(c, 4 * half);
	if (e)
		return e;
	/* The code takes 2 * half limbs, and x and y half limbs each after
	 * it. */
	uint64_t *const x = c->limbs + 2 * half;
	uint64_t *const y = x + half;
	e = morton_plugin_read(c, &fields[0], c->limbs, 2 * half, line ? "number"
	                       : morton_plugin_arg_names[MORTON_PLUGIN_ARG_N].data, line);
	if (e)
		return e;
	morton_deinterleave(x, y, c->limbs, half);
	struct pipe_field const out[] = {
		morton_plugin_number(c, x, half, ' '),
		morton_plugin_number(c, y, half, 0),
	};
	return mcp_slot_emit(c->slot, out, array_size(out));
}

#define MORTON_PLUGIN_ACTION_FN(id, name, fn, ...) fn,
static mcp_record_fn *const morton_plugin_actions[] = {
	MORTON_PLUGIN_ACTION_LIST(MORTON_PLUGIN_ACTION_FN)
};
#undef MORTON_PLUGIN_ACTION_FN

/* The step() of the kind: the next records of the call in @p slot. */
static void
morton_plugin_step (struct mcp_slot *slot)
{
	void **own = mcp_slot_own(slot);
	struct morton_plugin_call *const c = own ? *own : nullptr;
	/* The step can run on an idle loop, with another slot (TOOL_AWAY). */
	if (c) {
		c->slot = slot;
		(void)mcp_slot_records(slot, morton_plugin_actions[c->action], c);
	}
}

/* The drop() of the kind: frees the call of @p slot. */
static void
morton_plugin_drop (struct mcp_slot *slot)
{
	void **own = mcp_slot_own(slot);
	if (!own || !*own)
		return;
	struct morton_plugin_call *c = *own;
	free(c->limbs);
	free(c);
	*own = nullptr;
}

/* The type and the range of a number in the schema of the tool. */
#define MORTON_PLUGIN_WHOLE \
        "\"type\":[\"integer\",\"string\"],\"minimum\":0,\"maximum\":18446744073709551614,"

/* Returns the definition of morton as a new reference, or nullptr if
 * json-c cannot allocate memory.
 */
static struct json_object *
morton_plugin_definition (void const *service)
{
	(void)service;
	static_assert(NUMERAL_BASE_MAX == 36, "the base in the texts");
	static_assert(JB_UINT_MAX == UINT64_C(18446744073709551614), "the maximum in the schema");
	struct jb_form forms[2 * MORTON_PLUGIN_ACTIONS];
	size_t n = 0;
	for (size_t action = 0; action < MORTON_PLUGIN_ACTIONS; ++action) {
		forms[n++] = (struct jb_form){
			.args   = morton_plugin_numbers[action] | morton_plugin_extra,
			.action = action,
		};
		forms[n++] = (struct jb_form){
			.args   = A(INPUT) | morton_plugin_extra,
			.action = action,
		};
	}
	struct json_object *takes = jb_takes(morton_plugin_action_names, morton_plugin_arg_names,
	                                     forms, n);
	struct json_object *def = json_tokener_parse(
		"{\"name\":\"morton\",\"title\":\"Morton code\","
		"\"description\":\"The Morton code of two whole numbers, and the inverse. "
		"interleave alternates the bits of x and y: bit i of x is bit 2i of the code, and "
		"bit i of y is bit 2i+1. With the bits of x labeled 3210 and the bits of y dcba, "
		"the code is d3c2b1a0. The code is M(x) + 2M(y), where M(x) is the number of the "
		"Moser-de Bruijn sequence whose base-4 digits are the binary digits of x. "
		"deinterleave splits n into x, the bits at the even positions, and y, the bits at "
		"the odd positions. Pass the numbers in x and y or in n, or lines in input that "
		"start with them; in a pipeline, the numbers of the call before come as they are. "
		"The output is a line for each result: the code, or x and y.\","
		"\"annotations\":{\"readOnlyHint\":true,\"openWorldHint\":false}}");
	def = jb_set_or_free(def, "inputSchema", json_tokener_parse(
		"{\"type\":\"object\",\"properties\":{"
		"\"action\":{\"type\":\"string\",\"enum\":["
		XL_JOIN(",", ",", MORTON_PLUGIN_ACTION_LIST(XL_JSON)) "],\"description\":"
		"\"interleave: the code of x and y. deinterleave: x and y of the code n.\"},"
		"\"x\":{" MORTON_PLUGIN_WHOLE "\"description\":\"For interleave: the number of the "
		"even bits of the code, as a JSON integer or as a string without a sign: "
		"hexadecimal after 0x, binary after 0b, octal after 0, else decimal. A number from "
		"2^53 on should be a string, and one from 2^64 - 1 on must be.\"},"
		"\"y\":{" MORTON_PLUGIN_WHOLE "\"description\":\"For interleave: the number of the "
		"odd bits of the code, as x.\"},"
		"\"n\":{" MORTON_PLUGIN_WHOLE "\"description\":\"For deinterleave: the code, as "
		"x.\"},"
		"\"input\":{\"type\":\"string\",\"description\":\"Lines in place of the numbers: "
		"x and y at the start of each line for interleave, and n for deinterleave. Spaces "
		"and tabs split the numbers of a line, and a line without text is skipped.\"},"
		"\"base\":{\"type\":\"integer\",\"minimum\":2,\"maximum\":36,\"default\":16,"
		"\"description\":\"The base of the output, with the digits 0 to 9 and a to z, "
		"after 0b in the base 2, 0 in the base 8 and 0x in the base 16.\"},"
		"\"offset\":{\"type\":\"integer\",\"minimum\":0,\"description\":\""
		TOOL_OFFSET_ABOUT "\"}},"
		"\"required\":[\"action\"],\"additionalProperties\":false}"));
	return jb_set_takes(def, takes);
}

#undef MORTON_PLUGIN_WHOLE

/* Starts a call of morton in @p slot with the arguments @p args: checks
 * the arguments, and computes the result for the numbers of the arguments,
 * or for the first records of the input. A call with input that has more
 * records goes on in step().
 */
static void
morton_plugin_start (struct mcp_slot    *slot,
                     struct json_object *args)
{
	static_assert(JB_UINT_MAX == UINT64_C(18446744073709551614), "the text");
	static_assert(TOOL_OUTPUT_MAX == 16U << 20, "the size in the text");
	if (!slot)
		return;
	struct json_object *of[MORTON_PLUGIN_ARGS] = {};
	uint64_t seen = 0;
	struct cstr_view other = {};
	int const refusal = jb_args(args, morton_plugin_arg_names, MORTON_PLUGIN_ARGS, UINT64_MAX,
	                            of, &seen, &other);
	if (refusal) {
		mcp_slot_tellf(slot, TOOL_FAILED, refusal == ENODATA ? JB_NULL_TEXT
		               : "%.*s is not an argument of the tool.", (int)other.len, other.data);
		return;
	}
	/* The records of a pipe are the input, as the argument input is. */
	if (mcp_slot_piped(slot))
		seen |= A(INPUT);
	size_t const action = cstr_view_index(morton_plugin_action_names, MORTON_PLUGIN_ACTIONS,
	                                      jb_view(of[MORTON_PLUGIN_ARG_ACTION]));
	if (action == MORTON_PLUGIN_ACTIONS) {
		static struct cstr_view const actions = CSTR_VIEW_INIT(
			"The action argument must be one of: "
			XL_JOIN(", ", ", ", MORTON_PLUGIN_ACTION_LIST(XL_TEXT)) ".");
		mcp_slot_tell(slot, actions, TOOL_FAILED);
		return;
	}
	bool const records = seen & A(INPUT);
	uint64_t const needs = A(ACTION) | (records ? A(INPUT) : morton_plugin_numbers[action]);
	uint64_t const wrong = (needs & ~seen) | (seen & ~(needs | morton_plugin_extra));
	if (wrong) {
		unsigned const arg = stdc_trailing_zeros(wrong);
		mcp_slot_tellf(slot, TOOL_FAILED, needs >> arg & 1 ? "%s needs the argument %s."
		                                                    : "%s takes no argument %s.",
		               morton_plugin_action_names[action].data, morton_plugin_arg_names[arg].data);
		return;
	}
	uint64_t const base = seen & A(BASE) ? jb_count(of[MORTON_PLUGIN_ARG_BASE], NUMERAL_BASE_MAX)
	                                     : 16;
	if (base < 2) {
		mcp_slot_tell(slot, CSTR_VIEW("The base argument must be a whole number from 2 to 36."),
		              TOOL_FAILED);
		return;
	}
	/* The numbers of a call without input. json-c returns the text of a
	 * JSON integer as the string of the value, so a text field reads both.
	 * A string has its length, so a NUL in it is a byte that is no digit,
	 * as in a line of input. */
	struct pipe_field fields[2] = {};
	size_t count = 0;
	for (uint64_t m = seen & morton_plugin_numbers[action]; m; m &= m - 1) {
		unsigned const arg = stdc_trailing_zeros(m);
		struct json_object *const v = of[arg];
		bool const text = json_object_is_type(v, json_type_string);
		if (!text && !json_object_is_type(v, json_type_int)) {
			mcp_slot_tellf(slot, TOOL_FAILED, "The %s argument must be a JSON integer or a "
			               "string.", morton_plugin_arg_names[arg].data);
			return;
		}
		if (jb_uint(v, 0) > JB_UINT_MAX) {
			mcp_slot_tellf(slot, TOOL_FAILED, "The %s argument is a JSON integer over "
			               "18446744073709551614. Pass such a number as a string.",
			               morton_plugin_arg_names[arg].data);
			return;
		}
		fields[count++] = pipe_text(text ? jb_view(v) : cstr_view(json_object_get_string(v)), 0);
	}
	if (mcp_slot_offset(slot, args))
		return;
	struct morton_plugin_call *const c = malloc(sizeof *c);
	uint64_t *const limbs = malloc(MORTON_PLUGIN_ROOM * sizeof *limbs);
	if (!c || !limbs) {
		free(c);
		free(limbs);
		mcp_slot_fail(slot, ENOMEM);
		return;
	}
	*c = (struct morton_plugin_call){
		.slot   = slot,
		.limbs  = limbs,
		.cap    = MORTON_PLUGIN_ROOM,
		.base   = (uint32_t)base | (PIPE_PREFIXED >> base & 1 ? PIPE_PREFIX : 0),
		.action = (uint32_t)action,
	};
	*mcp_slot_own(slot) = c;
	if (records) {
		if (mcp_slot_records(slot, morton_plugin_actions[action], c))
			(void)mcp_slot_park(slot);
		return;
	}
	int const e = morton_plugin_actions[action](c, fields, count, 0);
	if (e == EFBIG)
		mcp_slot_tell(slot, CSTR_VIEW("The output would be over 16 MiB."), TOOL_FAILED);
	else if (e && e != EINVAL)
		mcp_slot_fail(slot, e);
	else if (!e)
		mcp_slot_finish(slot, 0);
}

#undef A

EXPORT
struct plugin const askai_plugin = {
	.tools = {
		{
			.definition = morton_plugin_definition,
			.start      = morton_plugin_start,
			.step       = morton_plugin_step,
			.drop       = morton_plugin_drop,
			.flags      = TOOL_LENT | TOOL_PAGED | TOOL_DETACH | TOOL_AWAY,
		},
	},
};
