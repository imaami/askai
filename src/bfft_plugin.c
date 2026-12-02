/* bfft_plugin.c - a plugin with one tool, bfft, that computes the binary
 * transforms of src/bfft.h of numbers of 2 to 256 bits: enc, dec, reenc
 * and rev.
 *
 * The output of a call is its results and nothing else, as the output of a
 * calculator: a line for each number, with 0x and bits / 4 hexadecimal
 * digits, one for 2 bits, or with base 2, 0b and bits binary digits.
 *
 * The number of a call is the argument n, a JSON integer or a string that
 * numeral_read() reads (src/numeral.h), or the numbers are in the argument
 * input, the items of its lines (src/plugin_in.h), so that the output of
 * debruijn and of collatz, a number at the start of each line, is an
 * input. A line without an item is skipped. A negative number stands for
 * its two's complement in bits bits, and a number that does not fit in
 * bits bits is refused.
 *
 * A call with input reads its lines in slices (src/plugin_in.h), and the
 * next step of the loop goes on with the next line.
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
#include "plugin.h"
#include "plugin_in.h"
#include "plugin_out.h"
#include "xlist.h"

PLUGIN_MANIFEST(.name = "bfft", .tools = { "bfft" });

static_assert((int)BFFT_LIMBS == (int)NUMERAL_LIMBS, "a number of numeral.h is one of bfft.h");

/* The arguments of the tool: X(ID, name). */
#define BFFT_PLUGIN_ARG_LIST(X) \
        X(ACTION, "action")     \
        X(BITS,   "bits")       \
        X(N,      "n")          \
        X(INPUT,  "input")      \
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
static void (*const bfft_plugin_transforms[])(uint64_t *, unsigned) = {
	BFFT_PLUGIN_ACTION_LIST(BFFT_PLUGIN_ACTION_FN)
};
#undef BFFT_PLUGIN_ACTION_FN

/* Every action takes one of these sets of arguments besides action. */
static uint64_t const bfft_plugin_forms[] = {
	A(BITS) | A(N) | A(BASE) | A(OFFSET),
	A(BITS) | A(INPUT) | A(BASE) | A(OFFSET),
};

/* A call with input, which can go on in later steps. */
struct bfft_plugin_call {
	struct plugin_out out;     /* the output and the slot of the call */
	struct plugin_in  in;      /* the lines of input */
	uint32_t          bits;    /* the width of a number */
	uint16_t          shift;   /* the bits of an output digit: 1 or 4 */
	uint16_t          action;  /* enum bfft_plugin_action */
};

/* The digits of a result, and of a number that it refuses, and the text
 * around them.
 */
enum { BFFT_PLUGIN_LINE = NUMERAL_BITS + 8 };

/* Writes to @p out the result of the action @p action for the number
 * @p text of @p bits bits, in digits of @p shift bits. @p what names the
 * number in a refusal: "The n argument" or "The number of line N of input".
 * Returns 0, or ends the call as failed with a refusal and returns EINVAL.
 */
static int
bfft_plugin_result (struct plugin_out *out,
                    struct cstr_view   text,
                    unsigned           bits,
                    unsigned           shift,
                    uint8_t            action,
                    char const        *what)
{
	uint64_t n[NUMERAL_LIMBS];
	int const e = numeral_read(n, NUMERAL_LIMBS, &(size_t){0}, text, 0, bits);
	if (e == EINVAL) {
		mcp_slot_tellf(out->slot, TOOL_FAILED, "%s must be an integer without a + sign: "
		               "hexadecimal after 0x, binary after 0b, octal after 0, else "
		               "decimal.", what);
		return EINVAL;
	}
	if (e || numeral_width(n, NUMERAL_LIMBS) > bits) {
		mcp_slot_tellf(out->slot, TOOL_FAILED, "%s does not fit in %u bits.", what, bits);
		return EINVAL;
	}
	bfft_plugin_transforms[action](n, bits);
	plugin_out_printf(out, BFFT_PLUGIN_LINE, "0%c%s\n", shift == 1 ? 'b' : 'x',
	                  numeral_digits(n, shift, (bits + shift - 1) / shift).text);
	return 0;
}

/* The plugin_in_fn of a call with input (src/plugin_in.h): the result for
 * the number @p item of the line @p line.
 */
static int
bfft_plugin_item (void             *call,
                  struct cstr_view  item,
                  uint64_t          line)
{
	struct bfft_plugin_call *const c = call;
	char what[64];
	(void)util_format(what, sizeof what, "The number of line %" PRIu64 " of input", line);
	return bfft_plugin_result(&c->out, item, c->bits, c->shift, c->action, what);
}

/* The step() of the kind: the next lines of the call in @p slot. */
static void
bfft_plugin_step (struct mcp_slot *slot)
{
	void **own = mcp_slot_own(slot);
	struct bfft_plugin_call *const c = own ? *own : nullptr;
	if (c)
		(void)plugin_in_slice(&c->in, &c->out, bfft_plugin_item, c);
}

/* The drop() of the kind: frees the call of @p slot. */
static void
bfft_plugin_drop (struct mcp_slot *slot)
{
	void **own = mcp_slot_own(slot);
	if (!own || !*own)
		return;
	struct bfft_plugin_call *c = *own;
	plugin_in_fini(&c->in);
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
		"256, like a fast Fourier transform with bits and xor. The even bits of a number "
		"of 2k bits are its bits 0, 2, 4 and so on as a number of k bits, and the odd "
		"bits are its bits 1, 3, 5 and so on. Pass one number in n, or lines in input "
		"that each start with a number, such as the output of debruijn. The output is a "
		"line for each number: 0x and bits/4 hexadecimal digits (one for 2 bits), or 0b "
		"and bits binary digits with base 2.\","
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
		"\"bits\":{\"type\":\"integer\",\"enum\":[2,4,8,16,32,64,128,256],"
		"\"description\":\"The width of the numbers.\"},"
		"\"n\":{\"type\":[\"integer\",\"string\"],\"description\":\"The number, as a "
		"JSON integer or as a string without a + sign: hexadecimal after 0x, binary "
		"after 0b, octal after 0, else decimal. A negative number stands for its two's "
		"complement in bits bits.\"},"
		"\"input\":{\"type\":\"string\",\"description\":\"Lines that start with a "
		"number as for n, in place of n. The text up to the first space or tab of a "
		"line is the number, and a line without text is skipped.\"},"
		"\"base\":{\"type\":\"integer\",\"enum\":[2,16],\"default\":16,"
		"\"description\":\"The base of the output digits.\"},"
		"\"offset\":{\"type\":\"integer\",\"minimum\":0,\"description\":\""
		TOOL_OFFSET_ABOUT "\"}},"
		"\"required\":[\"action\",\"bits\"],\"additionalProperties\":false}"));
	struct json_object *meta = jb_set_or_free(json_object_new_object(), "takes", takes);
	return jb_set_or_free(def, "_meta", jb_set_or_free(json_object_new_object(), "askai", meta));
}

/* Starts a call of bfft in @p slot with the arguments @p args: checks the
 * arguments, and computes the result for n, or for the first lines of
 * input. A call with input that has more lines goes on in step().
 */
static void
bfft_plugin_start (struct mcp_slot    *slot,
                   struct json_object *args)
{
	static_assert(JB_UINT_MAX == UINT64_C(18446744073709551614), "the text");
	if (!slot)
		return;
	struct json_object *of[BFFT_PLUGIN_ARGS] = {};
	uint64_t seen = 0;
	struct cstr_view other = {};
	if (jb_args(args, bfft_plugin_arg_names, BFFT_PLUGIN_ARGS, UINT64_MAX, of, &seen, &other)) {
		mcp_slot_tellf(slot, TOOL_FAILED, "%.*s is not an argument of the tool.",
		               (int)other.len, other.data);
		return;
	}
	size_t const action = cstr_view_index(bfft_plugin_action_names, BFFT_PLUGIN_ACTIONS,
	                                      jb_view(of[BFFT_PLUGIN_ARG_ACTION]));
	uint64_t const bits = jb_uint(of[BFFT_PLUGIN_ARG_BITS], 0);
	uint64_t const base = of[BFFT_PLUGIN_ARG_BASE] ? jb_uint(of[BFFT_PLUGIN_ARG_BASE], 0) : 16;
	struct json_object *const n = of[BFFT_PLUGIN_ARG_N];
	struct json_object *const input = of[BFFT_PLUGIN_ARG_INPUT];
	struct cstr_view const problem =
		action == BFFT_PLUGIN_ACTIONS
		? CSTR_VIEW("The action argument must be one of: "
		            XL_JOIN(", ", ", ", BFFT_PLUGIN_ACTION_LIST(XL_TEXT)) ".")
		: bits < 2 || bits > BFFT_BITS || bits & (bits - 1)
		? CSTR_VIEW("The bits argument must be 2, 4, 8, 16, 32, 64, 128 or 256.")
		: !n == !input
		? CSTR_VIEW("Pass one number in n or lines in input.")
		: base != 2 && base != 16
		? CSTR_VIEW("The base argument must be 2 or 16.")
		: input && !json_object_is_type(input, json_type_string)
		? CSTR_VIEW("The input argument must be a string.")
		: n && !json_object_is_type(n, json_type_string) && !json_object_is_type(n, json_type_int)
		? CSTR_VIEW("The n argument must be a JSON integer or a string.")
		: jb_uint(n, 0) > JB_UINT_MAX
		? CSTR_VIEW("The n argument is a JSON integer over 18446744073709551614. Pass such "
		            "a number as a string.")
		: cstr_view(nullptr);
	if (problem.data) {
		mcp_slot_tell(slot, problem, TOOL_FAILED);
		return;
	}
	if (mcp_slot_offset(slot, args))
		return;
	unsigned const shift = base == 2 ? 1 : 4;
	if (n) {
		struct plugin_out out = plugin_out(slot);
		/* json-c returns the text of a JSON integer as the string of the
		 * value, so numeral_read() reads both. */
		if (!bfft_plugin_result(&out, cstr_view(json_object_get_string(n)), (unsigned)bits,
		                        shift, (uint8_t)action, "The n argument"))
			plugin_out_end(&out);
		return;
	}
	struct bfft_plugin_call *c = malloc(sizeof *c);
	if (!c) {
		mcp_slot_fail(slot, ENOMEM);
		return;
	}
	*c = (struct bfft_plugin_call){
		.out    = plugin_out(slot),
		.in     = plugin_in(input),
		.bits   = (uint32_t)bits,
		.shift  = (uint16_t)shift,
		.action = (uint16_t)action,
	};
	*mcp_slot_own(slot) = c;
	if (plugin_in_slice(&c->in, &c->out, bfft_plugin_item, c))
		(void)mcp_slot_park(slot);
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
			.flags      = TOOL_LENT | TOOL_PAGED | TOOL_DETACH,
		},
	},
};
