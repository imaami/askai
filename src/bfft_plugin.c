/* bfft_plugin.c - a plugin with one tool, bfft, that computes the binary
 * transforms of src/bfft.h of numbers whose width is a power of two from 2
 * to 2^26 bits: enc, dec, reenc and rev.
 *
 * The output of a call is records of number fields (src/pipe.h): one for
 * the argument n, or one for each record of input, with the results of its
 * first numbers, as many as the argument fields says, 1 by default, each
 * transformed on its own. askai prints a record as a line of its numbers,
 * each of 0x and bits / 4 hexadecimal digits, one for 2 bits, or with
 * base 2, of 0b and bits binary digits, and in a pipeline, the next call
 * reads the numbers themselves.
 *
 * The number of a call is the argument n, a JSON integer or a string that
 * numeral_read() reads (src/numeral.h), or the numbers are the first fields
 * of the records of the input of the call (mcp_slot_records()): the lines of
 * the argument input, or the records of the call before in a pipeline
 * (mcp_slot_piped()). A negative number stands for its two's complement in
 * bits bits, and a number that does not fit in bits bits is refused. A
 * number of 2^26 bits is 8 MiB, and its record fits in a pipe, which holds
 * 16 MiB at most (PIPE_MAX), but a record of two such numbers does not. As
 * text, its 2^24 hexadecimal digits are more than the output of a call can
 * be, so at that width only a call whose numbers go to the next call of a
 * pipeline can write them, one number in each record.
 *
 * The plugin defines no options and creates no instances. check_bfft
 * (tests/askai.py) runs it.
 */
#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>

#include <json-c/json.h>

#include "bfft.h"
#include "compat.h"
#include "jb.h"
#include "numeral.h"
#include "pipe.h"
#include "plugin.h"
#include "xlist.h"

PLUGIN_MANIFEST(.name = "bfft", .tools = { "bfft" });

enum {
	BFFT_PLUGIN_BITS = 1 << 26,  /* the width of a number, at most */
};
/* A record of one number is a header word, the two header words of its
 * field and its limbs (src/pipe.c). */
static_assert(BFFT_PLUGIN_BITS / 64 + 3 <= PIPE_MAX, "a record of a number fits in a pipe");

/* The arguments of the tool: X(ID, name). */
#define BFFT_PLUGIN_ARG_LIST(X) \
        X(ACTION, "action")     \
        X(BITS,   "bits")       \
        X(N,      "n")          \
        X(INPUT,  "input")      \
        X(FIELDS, "fields")     \
        X(BASE,   "base")       \
        X(OFFSET, "offset")

#define BFFT_PLUGIN_ARG_ENUM(id, ...) BFFT_PLUGIN_ARG_##id,
enum bfft_plugin_arg : uint8_t {
	BFFT_PLUGIN_ARG_LIST(BFFT_PLUGIN_ARG_ENUM) BFFT_PLUGIN_ARGS
};
#undef BFFT_PLUGIN_ARG_ENUM

static struct cstr_view const bfft_plugin_arg_names[] = {
	BFFT_PLUGIN_ARG_LIST(XL_VIEW)
};

/* The bit of the argument @p id in a set of arguments. */
#define A(id) (UINT64_C(1) << BFFT_PLUGIN_ARG_##id)

/* The actions of the tool: X(ID, name, transform). */
#define BFFT_PLUGIN_ACTION_LIST(X)  \
        X(ENC,   "enc",   bfft_enc)   \
        X(DEC,   "dec",   bfft_dec)   \
        X(REENC, "reenc", bfft_reenc) \
        X(REV,   "rev",   bfft_rev)

#define BFFT_PLUGIN_ACTION_ENUM(id, ...) BFFT_PLUGIN_##id,
enum bfft_plugin_action : uint8_t {
	BFFT_PLUGIN_ACTION_LIST(BFFT_PLUGIN_ACTION_ENUM) BFFT_PLUGIN_ACTIONS
};
#undef BFFT_PLUGIN_ACTION_ENUM

static struct cstr_view const bfft_plugin_action_names[] = {
	BFFT_PLUGIN_ACTION_LIST(XL_VIEW)
};

#define BFFT_PLUGIN_ACTION_FN(id, name, fn) fn,
static bfft_fn *const bfft_plugin_transforms[] = {
	BFFT_PLUGIN_ACTION_LIST(BFFT_PLUGIN_ACTION_FN)
};
#undef BFFT_PLUGIN_ACTION_FN

/* Every action takes one of these sets of arguments besides action. */
static uint64_t const bfft_plugin_forms[] = {
	A(BITS) | A(N) | A(BASE) | A(OFFSET),
	A(BITS) | A(INPUT) | A(FIELDS) | A(BASE) | A(OFFSET),
};

/* A call: its slot, and the numbers and the scratch of its transform. */
struct bfft_plugin_call {
	struct mcp_slot *slot;
	uint64_t        *n;       /* fields numbers of limbs limbs, then limbs
	                             limbs of scratch */
	size_t           limbs;   /* the limbs of a number */
	size_t           bits;    /* the width of a number */
	uint32_t         action;  /* enum bfft_plugin_action */
	uint16_t         base;    /* the base of an output field, 16 or 2, with
	                             PIPE_PREFIX */
	uint16_t         fields;  /* the numbers of a record, from 1 to
	                             MCP_FIELDS */
};

/* Reads the number of the field @p f into the number @p i of the call
 * @p c, and transforms it. A refusal names the number @p i of the line
 * @p line of input, or the argument n for @p line 0. Returns 0, ENOMEM, or
 * EINVAL after the refusal.
 */
static int
bfft_plugin_read (struct bfft_plugin_call *c,
                  struct pipe_field const *f,
                  size_t                   i,
                  uint64_t                 line)
{
	uint64_t *const n = c->n + i * c->limbs;
	size_t len = 0;
	int const e = pipe_field_number(f, n, c->limbs, &len, c->bits);
	if (e == ENOMEM)
		return e;
	if (!e && numeral_width(n, c->limbs) <= c->bits) {
		bfft_plugin_transforms[c->action](n, c->bits, c->n + c->fields * c->limbs);
		return 0;
	}
	char what[64] = "The n argument";
	if (line && c->fields == 1)
		(void)util_format(what, sizeof what, "The number of line %" PRIu64 " of input", line);
	else if (line)
		(void)util_format(what, sizeof what, "Number %zu of line %" PRIu64 " of input", i + 1,
		                  line);
	if (e == EINVAL)
		mcp_slot_tellf(c->slot, TOOL_FAILED, "%s must be an integer without a + sign: "
		               "hexadecimal after 0x, binary after 0b, octal after 0, else decimal.",
		               what);
	else
		mcp_slot_tellf(c->slot, TOOL_FAILED, "%s does not fit in %zu bits.", what, c->bits);
	return EINVAL;
}

/* The mcp_record_fn of a call: the record of the results for the numbers
 * of the first c->fields of the @p n fields at @p fields, of the line
 * @p line of input, or of the argument n for @p line 0. Returns 0, ENOMEM,
 * the error of mcp_slot_emit(), or EINVAL after a refusal.
 */
static int
bfft_plugin_record (void                    *call,
                    struct pipe_field const *fields,
                    size_t                   n,
                    uint64_t                 line)
{
	struct bfft_plugin_call *const c = call;
	if (n < c->fields) {
		mcp_slot_tellf(c->slot, TOOL_FAILED, "Line %" PRIu64 " of input must start with %"
		               PRIu16 " numbers.", line, c->fields);
		return EINVAL;
	}
	struct pipe_field out[MCP_FIELDS];
	for (size_t i = 0; i < c->fields; ++i) {
		int const e = bfft_plugin_read(c, &fields[i], i, line);
		if (e)
			return e;
		out[i] = pipe_number(c->n + i * c->limbs, c->limbs, c->base, (uint32_t)c->bits,
		                     i + 1 < c->fields ? ' ' : 0);
	}
	return mcp_slot_emit(c->slot, out, c->fields);
}

/* The step() of the kind: the next records of the call in @p slot. */
static void
bfft_plugin_step (struct mcp_slot *slot)
{
	void **own = mcp_slot_own(slot);
	struct bfft_plugin_call *const c = own ? *own : nullptr;
	/* The step can run on an idle loop, with another slot (TOOL_AWAY). */
	if (c) {
		c->slot = slot;
		(void)mcp_slot_records(slot, bfft_plugin_record, c);
	}
}

/* The drop() of the kind: frees the call of @p slot. */
static void
bfft_plugin_drop (struct mcp_slot *slot)
{
	void **own = mcp_slot_own(slot);
	if (!own || !*own)
		return;
	struct bfft_plugin_call *c = *own;
	free(c->n);
	free(c);
	*own = nullptr;
}

/* Returns the definition of bfft as a new reference, or nullptr if json-c
 * cannot allocate memory.
 */
static struct json_object *
bfft_plugin_definition (void const *service)
{
	(void)service;
	static_assert(BFFT_PLUGIN_BITS == 67108864, "the width in the texts");
	static_assert(JB_UINT_MAX == UINT64_C(18446744073709551614), "the maximum in the schema");
	static_assert(JB_INT_MIN == -INT64_C(9223372036854775807), "the minimum in the schema");
	static_assert(MCP_FIELDS == 16, "the maximum in the schema");
	struct jb_form forms[BFFT_PLUGIN_ACTIONS * array_size(bfft_plugin_forms)];
	size_t n = 0;
	for (size_t action = 0; action < BFFT_PLUGIN_ACTIONS; ++action)
		for (size_t i = 0; i < array_size(bfft_plugin_forms); ++i)
			forms[n++] = (struct jb_form){ .args = bfft_plugin_forms[i], .action = action };
	struct json_object *takes = jb_takes(bfft_plugin_action_names, bfft_plugin_arg_names,
	                                     forms, n);
	struct json_object *def = json_tokener_parse(
		"{\"name\":\"bfft\",\"title\":\"Binary transforms\","
		"\"description\":\"Transforms of numbers of bits bits, a power of two from 2 to "
		"2^26, like a fast Fourier transform with bits and xor. The even bits of a "
		"number of 2k bits are its bits 0, 2, 4 and so on as a number of k bits, and "
		"the odd bits are its bits 1, 3, 5 and so on. Pass one number in n, or lines in "
		"input that each start with a number, such as the output of debruijn, or with as "
		"many numbers as fields says, such as x and y of morton deinterleave; in a "
		"pipeline, the numbers of the call before come as they are. The output is a "
		"line for n and for each line of input, with the result of each number: 0x and "
		"bits/4 hexadecimal digits (one for 2 bits), or 0b and bits binary digits with "
		"base 2.\","
		"\"annotations\":{\"readOnlyHint\":true,\"openWorldHint\":false}}");
	def = jb_set_or_free(def, "inputSchema", json_tokener_parse(
		"{\"type\":\"object\",\"properties\":{"
		"\"action\":{\"type\":\"string\",\"enum\":["
		XL_JOIN(",", ",", BFFT_PLUGIN_ACTION_LIST(XL_JSON)) "],\"description\":"
		"\"enc: the low k bits are the even bits xor the odd bits, and the high k bits "
		"are enc of the odd bits, down to 1 bit (a binary Haar wavelet transform). dec: "
		"the inverse of enc. reenc: as enc, but the low k bits are reenc of the even bits "
		"xor the odd bits. reenc is its own inverse: bit i is the xor of the bits j whose "
		"index has a 1 wherever i reversed in log2(bits) bits has one (the binary Moebius "
		"transform in bit-reversed order). rev: the bits in reverse order.\"},"
		"\"bits\":{\"type\":\"integer\",\"minimum\":2,\"maximum\":67108864,"
		"\"description\":\"The width of the numbers: a power of two from 2 to 2^26.\"},"
		"\"n\":{\"type\":[\"integer\",\"string\"],\"minimum\":-9223372036854775807,"
		"\"maximum\":18446744073709551614,\"description\":\"The number, as a JSON integer "
		"or as a string without a + sign: hexadecimal after 0x, binary after 0b, octal "
		"after 0, else decimal. A number from 2^53 on or from -2^53 down should be a "
		"string, and one from 2^64 - 1 on or from -2^63 down must be. A negative number "
		"stands for its two's complement in bits bits.\"},"
		"\"input\":{\"type\":\"string\",\"description\":\"Lines in place of n that "
		"start with a number as for n, or with as many as fields says. Spaces and tabs "
		"split the numbers of a line, the rest of the line is not read, and a line "
		"without text is skipped.\"},"
		"\"fields\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":16,\"default\":1,"
		"\"description\":\"With input: the numbers at the start of each line, each "
		"transformed on its own, such as x and y of morton deinterleave. A line of fewer "
		"numbers is refused.\"},"
		"\"base\":{\"type\":\"integer\",\"enum\":[2,16],\"default\":16,"
		"\"description\":\"The base of the output digits.\"},"
		"\"offset\":{\"type\":\"integer\",\"minimum\":0,\"description\":\""
		TOOL_OFFSET_ABOUT "\"}},"
		"\"required\":[\"action\",\"bits\"],\"additionalProperties\":false}"));
	return jb_set_takes(def, takes);
}

/* Starts a call of bfft in @p slot with the arguments @p args: checks the
 * arguments, and computes the result for n, or for the first records of
 * the input. A call with input that has more records goes on in step().
 */
static void
bfft_plugin_start (struct mcp_slot    *slot,
                   struct json_object *args)
{
	static_assert(JB_UINT_MAX == UINT64_C(18446744073709551614), "the text");
	static_assert(JB_INT_MIN == -INT64_C(9223372036854775807), "the text");
	static_assert(TOOL_OUTPUT_MAX == 16U << 20, "the size in the text");
	static_assert(MCP_FIELDS == 16, "the text");
	if (!slot)
		return;
	struct json_object *of[BFFT_PLUGIN_ARGS] = {};
	uint64_t seen = 0;
	struct cstr_view other = {};
	int const refusal = jb_args(args, bfft_plugin_arg_names, BFFT_PLUGIN_ARGS, UINT64_MAX, of,
	                            &seen, &other);
	if (refusal) {
		mcp_slot_tellf(slot, TOOL_FAILED, refusal == ENODATA ? JB_NULL_TEXT
		               : "%.*s is not an argument of the tool.", (int)other.len, other.data);
		return;
	}
	size_t const action = cstr_view_index(bfft_plugin_action_names, BFFT_PLUGIN_ACTIONS,
	                                      jb_view(of[BFFT_PLUGIN_ARG_ACTION]));
	uint64_t const bits = jb_uint(of[BFFT_PLUGIN_ARG_BITS], 0);
	uint64_t const base = of[BFFT_PLUGIN_ARG_BASE] ? jb_uint(of[BFFT_PLUGIN_ARG_BASE], 0) : 16;
	struct json_object *const n = of[BFFT_PLUGIN_ARG_N];
	struct json_object *const input = of[BFFT_PLUGIN_ARG_INPUT];
	struct json_object *const fields = of[BFFT_PLUGIN_ARG_FIELDS];
	uint64_t const count = fields ? jb_count(fields, MCP_FIELDS) : 1;
	bool const records = input || mcp_slot_piped(slot);
	struct cstr_view const problem =
		action == BFFT_PLUGIN_ACTIONS
		? CSTR_VIEW("The action argument must be one of: "
		            XL_JOIN(", ", ", ", BFFT_PLUGIN_ACTION_LIST(XL_TEXT)) ".")
		: bits < 2 || bits > BFFT_PLUGIN_BITS || bits & (bits - 1)
		? CSTR_VIEW("The bits argument must be a power of two from 2 to 67108864.")
		: !n == !records || (input && mcp_slot_piped(slot))
		? CSTR_VIEW("Pass one number in n or lines in input.")
		: fields && !records
		? CSTR_VIEW("A call with n takes no argument fields.")
		: !count
		? CSTR_VIEW("The fields argument must be a whole number from 1 to 16.")
		: base != 2 && base != 16
		? CSTR_VIEW("The base argument must be 2 or 16.")
		: n && !json_object_is_type(n, json_type_string) && !json_object_is_type(n, json_type_int)
		? CSTR_VIEW("The n argument must be a JSON integer or a string.")
		: jb_uint(n, 0) > JB_UINT_MAX || jb_int(n, 0) < JB_INT_MIN
		? CSTR_VIEW("The n argument is a JSON integer over 18446744073709551614 or under "
		            "-9223372036854775807. Pass such a number as a string.")
		: cstr_view(nullptr);
	if (problem.data) {
		mcp_slot_tell(slot, problem, TOOL_FAILED);
		return;
	}
	if (mcp_slot_offset(slot, args))
		return;
	size_t const limbs = bits > 64 ? bits / 64 : 1;
	struct bfft_plugin_call *const c = malloc(sizeof *c);
	uint64_t *const number = calloc((count + 1) * limbs, sizeof *number);
	if (!c || !number) {
		free(c);
		free(number);
		mcp_slot_fail(slot, ENOMEM);
		return;
	}
	*c = (struct bfft_plugin_call){
		.slot   = slot,
		.n      = number,
		.limbs  = limbs,
		.bits   = bits,
		.action = (uint32_t)action,
		.base   = (uint16_t)(base | PIPE_PREFIX),
		.fields = (uint16_t)count,
	};
	*mcp_slot_own(slot) = c;
	if (records) {
		if (mcp_slot_records(slot, bfft_plugin_record, c))
			(void)mcp_slot_park(slot);
		return;
	}
	/* json-c returns the text of a JSON integer as the string of the
	 * value, so a text field reads both. A string has its length, so a
	 * NUL in it is a byte that is no digit, as in a line of input. */
	struct cstr_view const text = json_object_is_type(n, json_type_string)
	                            ? jb_view(n) : cstr_view(json_object_get_string(n));
	struct pipe_field const field = pipe_text(text, 0);
	int const e = bfft_plugin_record(c, &field, 1, 0);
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
			.definition = bfft_plugin_definition,
			.start      = bfft_plugin_start,
			.step       = bfft_plugin_step,
			.drop       = bfft_plugin_drop,
			.flags      = TOOL_LENT | TOOL_PAGED | TOOL_DETACH | TOOL_AWAY,
		},
	},
};
