/* debruijn_plugin.c - a plugin with one tool, debruijn, that explores the
 * tree of the binary de Bruijn sequences of the orders 2 to 8. In the
 * library, a sequence is named a word. src/debruijn.h is the library of
 * the orders 2 to 6, where a sequence is one uint64_t. src/debruijn_wide.h
 * is the library of the orders 7 and 8, where a sequence is 128 or 256
 * bits in 64-bit limbs.
 *
 * A sequence of order n is 2^n bits long, and every value of n bits is in
 * the sequence once, also across the end of the sequence to its start. The
 * sequences of the library start with n zero bits. The sequence 0x3 of
 * order 2 is the root of the tree. A sequence of order n from 2 to 7 is the
 * parent of one sequence of order n + 1 for each mask from 0 to
 * 2^(2^(n-1)-1) - 1 (debruijn_expand()), and a sequence of order 3 to 8 is
 * the child of exactly one sequence (debruijn_collapse()). The address of
 * a sequence is the masks on the way from the root to the sequence, such
 * as 1.7.127.32767. The masks 0 lead to the numerically first sequence of
 * each order, and the largest masks to the last. The rank of a sequence is
 * its position among the sequences of its order, sorted as unsigned
 * numbers and counted from 0 (debruijn_rank()).
 *
 * The output of an action is its result and nothing else, as the output of
 * a calculator:
 *
 * - expand: the child of a sequence for a mask, such as 0x07dcd629.
 * - collapse: the parent of a sequence and the mask of the sequence in the
 *   parent, such as 0x0f65 127.
 * - path: the sequences on the way from the root to a sequence, without
 *   the root, as 1d.0f65.07dcd629.03f79d71b4cb0a89.
 * - address: the address of a sequence, such as 1.7.127.32767.
 * - children: the children of a sequence from the mask first on, at most
 *   limit of them, one on a line.
 * - windows: for each bit index of a sequence, from the least significant
 *   bit, the value of the order bits from the index up, one on a line.
 * - cycles: the cycles of the bit indexes of a sequence that was rotated
 *   left by rot bits. The value that windows prints for an index is the
 *   next index. One cycle on a line, as 0 15 14 12.
 * - rank: the rank of a sequence.
 * - unrank: the sequence at a rank of an order, and its address, as
 *   0x021d16a7b37e4ae3 0.1.100.10548.
 * - ordered: rows as for unrank, from rank first on, at most limit rows.
 *
 * The sequence of an action is in the arguments of a call in one of three
 * forms, or the sequences are in input (debruijn_plugin_rule_needs()): the
 * argument seq is the sequence as a number, the argument addr is the
 * address of the sequence, and the arguments order and rank are the rank
 * of the sequence in the order. A call with two of the forms is refused.
 * The root is no address, because an address is at least one mask. unrank
 * takes order and rank only, and ordered takes no sequence.
 *
 * A number in a string is of up to 256 bits, in the notation that
 * strtoll() reads with the base 0, but without a + sign
 * (numeral_read() of src/numeral.h): hexadecimal after 0x, binary after 0b, octal
 * after 0, else decimal. seq and each mask of addr are such numbers, and
 * rank, mask, rot and first are JSON integers or such numbers. A prefix on
 * the leftmost mask of an address is the base of all its masks, so
 * 0b1.110.1010101.111110000011111 is binary. A negative seq, or a negative
 * mask of addr, stands for its two's complement in the bits of the
 * sequence or mask: 2^n bits for a sequence of order n, which then needs
 * the argument order, and 2^(n-1) - 1 bits for a mask that expands a
 * sequence of order n. rank, mask, rot and first are not negative. The
 * sequences in the output are hexadecimal, and the ranks are decimal.
 *
 * seq can be a sequence in any rotation. An action rotates seq to start
 * with its n zero bits (debruijn_normalize()) before the library reads it,
 * and windows and cycles read seq without that rotation. Without the
 * argument order, the order is computed from the bit width of seq: a
 * rotation of a sequence of order n is 2^n - n to 2^n bits wide.
 *
 * The output of an action is records (src/pipe.h), which askai prints as
 * the lines above, and which the next call of a pipeline reads as they
 * are. In place of seq, the sequences are the first fields of the records
 * of the input of the call (mcp_slot_records()): the lines of the argument
 * input, such as the output of children, or the records of the call
 * before in a pipeline. The action runs for each sequence as for seq, with
 * the other arguments of the call, and its output is the outputs in the
 * order of the records. A refusal of a sequence starts with its line.
 *
 * The plugin defines no options and creates no instances. A call without
 * input ends before its start() returns. check_debruijn (tests/askai.py)
 * runs it.
 */
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdbit.h>
#include <stdint.h>
#include <stdlib.h>

#include <json-c/json.h>

#include "compat.h"
#include "debruijn.h"
#include "debruijn_wide.h"
#include "dstr.h"
#include "jb.h"
#include "numeral.h"
#include "pipe.h"
#include "plugin.h"
#include "util.h"
#include "xlist.h"

PLUGIN_MANIFEST(.name = "debruijn", .tools = { "debruijn" });

enum {
	DEBRUIJN_PLUGIN_LIMIT = 64,     /* the default of the argument limit */
	DEBRUIJN_PLUGIN_DEPTH = DEBRUIJN_WIDE_MAX_ORDER - DEBRUIJN_MIN_ORDER,
	                                /* masks in an address, at most */
};

/* The arguments of the tool: X(ID, name). */
#define DEBRUIJN_PLUGIN_ARG_LIST(X) \
        X(ACTION, "action")         \
        X(SEQ,    "seq")            \
        X(INPUT,  "input")          \
        X(ORDER,  "order")          \
        X(ADDR,   "addr")           \
        X(RANK,   "rank")           \
        X(MASK,   "mask")           \
        X(ROT,    "rot")            \
        X(FIRST,  "first")          \
        X(LIMIT,  "limit")          \
        X(OFFSET, "offset")

#define DEBRUIJN_PLUGIN_ARG_ENUM(id, ...) DEBRUIJN_PLUGIN_ARG_##id,
enum debruijn_plugin_arg : uint8_t {
	DEBRUIJN_PLUGIN_ARG_LIST(DEBRUIJN_PLUGIN_ARG_ENUM) DEBRUIJN_PLUGIN_ARGS
};
#undef DEBRUIJN_PLUGIN_ARG_ENUM

static struct cstr_view const debruijn_plugin_arg_names[] = {
	DEBRUIJN_PLUGIN_ARG_LIST(XL_VIEW)
};

/* The bit of the argument @p id in a set of arguments. */
#define A(id) (UINT64_C(1) << DEBRUIJN_PLUGIN_ARG_##id)

/* The actions of the tool: X(ID, name, needs, low, high, cap).
 * - needs: the arguments that a call of the action must contain. If needs
 *   contains seq, the call contains the sequence in one of the three forms
 *   (debruijn_plugin_rule_needs()), and order is optional beside seq.
 * - low, high: the smallest and the largest order of the sequence of the
 *   action. expand and children compute sequences of the next order, so
 *   their largest order is 7. collapse, path and address compute the
 *   parent of the sequence, so their smallest order is 3.
 * - cap: the largest limit of an action that takes first and limit, and 0
 *   for an action that takes neither. The largest limit of children is
 *   smaller from order 6 (debruijn_plugin_cap()).
 * A call of every action can contain offset.
 */
#define DEBRUIJN_PLUGIN_ACTION_LIST(X)                             \
        X(EXPAND,   "expand",   A(SEQ) | A(MASK),   2, 7, 0)       \
        X(COLLAPSE, "collapse", A(SEQ),             3, 8, 0)       \
        X(PATH,     "path",     A(SEQ),             3, 8, 0)       \
        X(ADDRESS,  "address",  A(SEQ),             3, 8, 0)       \
        X(CHILDREN, "children", A(SEQ),             2, 7, 32768)   \
        X(WINDOWS,  "windows",  A(SEQ),             2, 8, 0)       \
        X(CYCLES,   "cycles",   A(SEQ) | A(ROT),    2, 8, 0)       \
        X(RANK,     "rank",     A(SEQ),             2, 8, 0)       \
        X(UNRANK,   "unrank",   A(ORDER) | A(RANK), 2, 8, 0)       \
        X(ORDERED,  "ordered",  A(ORDER),           2, 8, 256)
static_assert(DEBRUIJN_MIN_ORDER == 2 && DEBRUIJN_MAX_ORDER == 6 &&
              DEBRUIJN_WIDE_MAX_ORDER == 8, "the orders in the list and in the texts");

/* A call of each action contains seq, in one of its forms, or order, so
 * the order of each call is known. low to high are orders of the library.
 */
#define DEBRUIJN_PLUGIN_ACTION_CHECK(id, name, needs, low, high, cap)          \
        static_assert(((needs) & (A(SEQ) | A(ORDER))) &&                       \
                      DEBRUIJN_MIN_ORDER <= (low) && (low) <= (high) &&        \
                      (high) <= DEBRUIJN_WIDE_MAX_ORDER, name);
DEBRUIJN_PLUGIN_ACTION_LIST(DEBRUIJN_PLUGIN_ACTION_CHECK)
#undef DEBRUIJN_PLUGIN_ACTION_CHECK

#define DEBRUIJN_PLUGIN_ACTION_ENUM(id, ...) DEBRUIJN_PLUGIN_##id,
enum debruijn_plugin_action : uint8_t {
	DEBRUIJN_PLUGIN_ACTION_LIST(DEBRUIJN_PLUGIN_ACTION_ENUM) DEBRUIJN_PLUGIN_ACTIONS
};
#undef DEBRUIJN_PLUGIN_ACTION_ENUM

static struct cstr_view const debruijn_plugin_action_names[] = {
	DEBRUIJN_PLUGIN_ACTION_LIST(XL_VIEW)
};

/* The rule of an action: the columns of its row in the list of actions. */
struct debruijn_plugin_rule {
	uint32_t needs;
	unsigned cap;
	unsigned low;
	unsigned high;
};

#define DEBRUIJN_PLUGIN_ACTION_RULE(id, name, needs_, low_, high_, cap_) \
        { .needs = (needs_), .cap = (cap_), .low = (low_), .high = (high_) },
static struct debruijn_plugin_rule const debruijn_plugin_rules[] = {
	DEBRUIJN_PLUGIN_ACTION_LIST(DEBRUIJN_PLUGIN_ACTION_RULE)
};
#undef DEBRUIJN_PLUGIN_ACTION_RULE

/* Returns the largest limit of a call of the action @p action for a
 * sequence of the order @p order, which is an order of the action, or 0
 * for every order: the cap of the rule of the action, and less for the
 * children of a sequence of order 6 or 7. A call runs on the thread of a client loop, where the
 * watchdog of askai reports a turn of more than 20 ms. 32768 children of a
 * sequence of order 5 take 11 ms. A child of a sequence of order 6 or 7 is
 * two or four limbs, and 32768 of them take 28 or 69 ms. 8192 and 4096 of
 * them take about 8 ms.
 */
static unsigned
debruijn_plugin_cap (size_t   action,
                     unsigned order)
{
	static uint16_t const wide[] = { 8192, 4096 };
	static_assert(DEBRUIJN_MAX_ORDER + array_size(wide) == DEBRUIJN_WIDE_MAX_ORDER,
	              "a cap for each order of a sequence with wide children");
	if (action == DEBRUIJN_PLUGIN_CHILDREN && order >= DEBRUIJN_MAX_ORDER)
		return wide[order - DEBRUIJN_MAX_ORDER];
	return debruijn_plugin_rules[action].cap;
}

/* Returns the largest mask of a sequence of the order @p order from 2 to
 * 7: a mask of that order is 2^(order-1) - 1 bits wide.
 */
static uint64_t
debruijn_plugin_masks (unsigned order)
{
	return (UINT64_C(1) << ((1U << (order - 1U)) - 1U)) - 1U;
}

/* Returns the largest rank of the order @p order from 2 to 8: the
 * sequences of an order are 2^(2^(order-1) - order).
 */
static struct debruijn_wide
debruijn_plugin_ranks (unsigned order)
{
	struct debruijn_wide ranks;
	numeral_ones(ranks.limb, DEBRUIJN_WIDE_LIMBS, (1U << (order - 1U)) - order);
	return ranks;
}

/* Returns true if @p a is over @p b. */
static bool
debruijn_plugin_over (struct debruijn_wide const *a,
                      struct debruijn_wide const *b)
{
	unsigned limb = DEBRUIJN_WIDE_LIMBS - 1;
	while (limb && a->limb[limb] == b->limb[limb])
		--limb;
	return a->limb[limb] > b->limb[limb];
}

/* The digits of a number of up to 256 bits and a NUL, for a refusal. */
struct debruijn_plugin_text {
	char text[80];
};

/* Returns the digits of @p n for a refusal: in decimal if @p order is 0,
 * else in hexadecimal at the width of the order @p order, a digit for each
 * 4 of the 2^order bits of a sequence, or one digit for an order under 2,
 * which is the order of no sequence. A wider number has all its digits.
 */
static struct debruijn_plugin_text
debruijn_plugin_text (struct debruijn_wide const *n,
                      unsigned                    order)
{
	struct debruijn_plugin_text ret = {};
	dstr_auto text = DSTR_INIT;
	unsigned const digits = order >= DEBRUIJN_MIN_ORDER ? 1U << order >> 2U : 1U;
	if (!numeral_print(n->limb, DEBRUIJN_WIDE_LIMBS, order ? 16 : 10, order ? digits : 0, &text))
		memcpy(ret.text, dstr_get(&text), dstr_len(&text) < sizeof ret.text
		                                  ? dstr_len(&text) : sizeof ret.text - 1);
	return ret;
}

/* Returns the field of the sequence @p seq of the order @p order, from 2 to
 * 8, in hexadecimal at the width of the order: after 0x if @p prefix is
 * PIPE_PREFIX, without a prefix if it is 0. @p sep prints after it.
 */
static struct pipe_field
debruijn_plugin_seq (struct debruijn_wide const *seq,
                     unsigned                    order,
                     uint16_t                    prefix,
                     uint16_t                    sep)
{
	return pipe_number(seq->limb, order > 6U ? (size_t)1 << (order - 6U) : 1, 16 | prefix,
	                   1U << order, sep);
}

/* Ends the call of @p slot after its output, with the error @p e of a
 * function that wrote records, if any, as mcp_slot_records() does. A call
 * that a refusal has ended stays as it is.
 */
static void
debruijn_plugin_end (struct mcp_slot *slot,
                     int              e)
{
	static_assert(TOOL_OUTPUT_MAX == 16U << 20, "the size in the text");
	if (e == EFBIG)
		mcp_slot_tell(slot, CSTR_VIEW("The output would be over 16 MiB."), TOOL_FAILED);
	else if (e)
		mcp_slot_fail(slot, e);
	else
		mcp_slot_finish(slot, 0);
}

/* Reads the address @p text, 1 to 6 masks with a dot between two, each a
 * number as numeral_read() reads it, into @p masks. A prefix on
 * the leftmost mask is the base of all the masks. Without it, each mask is
 * read in the base of its own prefix. Stores the number of masks in
 * @p *n. Returns 0 or EINVAL.
 */
static int
debruijn_plugin_address (struct cstr_view  text,
                         uint64_t          masks[static DEBRUIJN_PLUGIN_DEPTH],
                         unsigned         *n)
{
	unsigned const base = numeral_base(text);
	*n = 0;
	for (struct cstr_view part = {}; text.len || !*n; ) {
		if (*n == DEBRUIJN_PLUGIN_DEPTH)
			return EINVAL;
		if (!cstr_view_cut(&text, '.', &part)) {
			part = text;
			text = cstr_view(nullptr);
		} else if (!text.len) {
			/* A dot ends no address. */
			return EINVAL;
		}
		/* Mask n expands a sequence of order n + 2, and is
		 * 2^(n+1) - 1 bits wide. */
		struct debruijn_wide value;
		int const e = numeral_read(value.limb, DEBRUIJN_WIDE_LIMBS, &(size_t){0}, part,
		                           *n ? base : 0, (1U << (*n + 1U)) - 1U);
		if (e || numeral_width(value.limb, DEBRUIJN_WIDE_LIMBS) > 64U)
			return EINVAL;
		masks[(*n)++] = value.limb[0];
	}
	return 0;
}

/* Returns the smallest order n from 2 to 8 with 2^n at least the bit width
 * of @p seq, for @p seq from 3. A rotation of a sequence of order n is
 * 2^n - n to 2^n bits wide: the n zero bits of the sequence can be at its
 * top, in whole or in part, or not. Returns 0 for 0, and 1 for 1 and 2:
 * these numbers are rotations of no sequence, and their orders are no
 * orders of the library.
 */
static unsigned
debruijn_plugin_order (struct debruijn_wide const *seq)
{
	unsigned const width = numeral_width(seq->limb, DEBRUIJN_WIDE_LIMBS);
	return stdc_bit_width(width - (width > 2U) - (width == 2U && seq->limb[0] == 2U));
}

/* Ends the call of @p slot as failed with the text that printf() formats
 * from @p fmt, after "Line N of input: " if @p line is not 0.
 */
[[gnu::format(printf, 3, 4)]]
static void
debruijn_plugin_refuse (struct mcp_slot *slot,
                        uint64_t         line,
                        char const      *fmt,
                        ...)
{
	char text[TOOL_TELL_MAX];
	size_t const len = line ? util_format(text, sizeof text, "Line %" PRIu64 " of input: ",
	                                      line) : 0;
	va_list ap;
	va_start(ap, fmt);
	(void)util_vformat(text + len, sizeof text - len, fmt, ap);
	va_end(ap);
	mcp_slot_tell(slot, cstr_view(text), TOOL_FAILED);
}

/* Refuses the number @p seq, which is no rotation of a sequence of the
 * order @p order, or of any order if @p order is under 2, from the line
 * @p line of input, or from the arguments if @p line is 0.
 */
static void
debruijn_plugin_no_sequence (struct mcp_slot            *slot,
                             struct debruijn_wide const *seq,
                             unsigned                    order,
                             uint64_t                    line)
{
	struct debruijn_plugin_text const hex = debruijn_plugin_text(seq, order < 2U ? 1U : order);
	if (order >= DEBRUIJN_MIN_ORDER)
		debruijn_plugin_refuse(slot, line, "0x%s is no sequence of order %u.", hex.text, order);
	else
		debruijn_plugin_refuse(slot, line, "0x%s is no sequence of any order from %d to %d.",
		                       hex.text, DEBRUIJN_MIN_ORDER, DEBRUIJN_WIDE_MAX_ORDER);
}

/* Refuses the sequence of the line @p line of input, or the argument seq
 * if @p line is 0, for the error @p e of numeral_read().
 */
static void
debruijn_plugin_no_number (struct mcp_slot *slot,
                           int              e,
                           uint64_t         line)
{
	char const *const seq = line ? "sequence" : "seq";
	switch (e) {
	case ERANGE:
		debruijn_plugin_refuse(slot, line, "The %s%s must be a number of at most 256 bits.",
		                       seq, line ? "" : " argument");
		return;
	case EDOM:
		debruijn_plugin_refuse(slot, line, "A negative %s needs the argument order: a "
		                       "sequence of order n is 2^n bits long.", seq);
		return;
	case EOVERFLOW:
		debruijn_plugin_refuse(slot, line, "A negative %s stands for its two's complement in "
		                       "the 2^order bits of the sequence, and this number is under "
		                       "-2^(2^order - 1).", seq);
		return;
	default:
		debruijn_plugin_refuse(slot, line, "The %s must be %snumber without a + sign: "
		                       "hexadecimal after 0x, binary after 0b, octal after 0, else "
		                       "decimal.", line ? "sequence" : "seq argument",
		                       line ? "a " : "a string of a ");
	}
}

/* Rotates @p seq of the order @p order, from 2 to 8, to start with its
 * zero bits: debruijn_normalize() for a sequence of one limb, and
 * debruijn_wide_normalize() above it. Returns 0 or EINVAL.
 */
static int
debruijn_plugin_normalize (struct debruijn_wide *seq,
                           unsigned              order)
{
	if (order > DEBRUIJN_MAX_ORDER)
		return debruijn_wide_normalize(seq, order);
	return numeral_width(seq->limb, DEBRUIJN_WIDE_LIMBS) > 64U
	       ? EINVAL : debruijn_normalize(&seq->limb[0], order);
}

/* Stores in @p *child the child of @p seed of the order @p order, from 2
 * to 7, for @p mask: debruijn_expand() for a child of one limb, and
 * debruijn_wide_expand() above it. @p child can be @p seed. Returns 0 or
 * EINVAL.
 */
static int
debruijn_plugin_child (struct debruijn_wide       *child,
                       struct debruijn_wide const *seed,
                       unsigned                    order,
                       uint64_t                    mask)
{
	if (order >= DEBRUIJN_MAX_ORDER)
		return debruijn_wide_expand(child, seed, order, mask);
	/* seed can be child. */
	uint64_t const word = seed->limb[0];
	*child = (struct debruijn_wide){};
	return mask > UINT32_MAX ? EINVAL
	                         : debruijn_expand(&child->limb[0], word, order, (unsigned)mask);
}

/* Stores in @p *parent the parent of @p seq of the order @p order, from 3
 * to 8, and in @p *mask the mask of @p seq in the parent: debruijn_collapse()
 * for a sequence of one limb, and debruijn_wide_collapse() above it.
 * Returns 0 or EINVAL.
 */
static int
debruijn_plugin_parent (struct debruijn_wide       *parent,
                        uint64_t                   *mask,
                        struct debruijn_wide const *seq,
                        unsigned                    order)
{
	if (order > DEBRUIJN_MAX_ORDER)
		return debruijn_wide_collapse(parent, mask, seq, order);
	unsigned choices = 0;
	*parent = (struct debruijn_wide){};
	int const e = debruijn_collapse(&parent->limb[0], &choices, seq->limb[0], order);
	*mask = choices;
	return e;
}

/* The function and the argument that debruijn_plugin_narrow() passes a
 * sequence of one limb to.
 */
struct debruijn_plugin_emit {
	debruijn_wide_emit_fn *emit;
	void                  *arg;
};

/* Passes the sequence @p word of debruijn_ordered() to the function of the
 * struct debruijn_plugin_emit at @p arg.
 */
static int
debruijn_plugin_narrow (uint64_t  word,
                        unsigned  order,
                        void     *arg)
{
	struct debruijn_plugin_emit const *const to = arg;
	struct debruijn_wide const seq = { { word } };
	return to->emit(&seq, order, to->arg);
}

/* Passes at most @p limit sequences of the order @p order, from 2 to 8, to
 * @p emit in numeric order, from the rank @p first on: debruijn_ordered()
 * for sequences of one limb, and debruijn_wide_ordered() above it. Returns
 * 0 or the first error.
 *
 * A page of the order 6 from a rank above 0 is also a page of
 * debruijn_wide_ordered(). The way to the first sequence is counts of
 * sequences, for which debruijn_ordered() computes a determinant each and
 * debruijn_wide_ordered() changes a stored inverse: 0.39 ms against 0.08 ms
 * at the order 6, and 20 against 18 microseconds at the order 5. The
 * sequences after the first take a third of the time in one limb, so a
 * page from the rank 0 is a page of debruijn_ordered().
 */
static int
debruijn_plugin_ordered (unsigned                    order,
                         struct debruijn_wide const *first,
                         unsigned                    limit,
                         debruijn_wide_emit_fn      *emit,
                         void                       *arg)
{
	if (order > DEBRUIJN_MAX_ORDER ||
	    (order == DEBRUIJN_MAX_ORDER && numeral_width(first->limb, DEBRUIJN_WIDE_LIMBS)))
		return debruijn_wide_ordered(order, first, limit, emit, arg);
	/* debruijn_ordered() emits nothing from a rank past the last. */
	struct debruijn_plugin_emit to = { emit, arg };
	return debruijn_ordered(order, numeral_width(first->limb, DEBRUIJN_WIDE_LIMBS) > 32U ? UINT32_MAX
	                                                                 : (unsigned)first->limb[0],
	                        limit, debruijn_plugin_narrow, &to);
}

/* expand: the child of @p seq for @p mask. Returns 0, or EINVAL if @p seq
 * is no sequence of the order @p order.
 */
static int
debruijn_plugin_expand (struct mcp_slot            *slot,
                        struct debruijn_wide const *seq,
                        unsigned                    order,
                        uint64_t                    mask)
{
	struct debruijn_wide child;
	if (debruijn_plugin_child(&child, seq, order, mask))
		return EINVAL;
	struct pipe_field const field = debruijn_plugin_seq(&child, order + 1U, PIPE_PREFIX, 0);
	return mcp_slot_emit(slot, &field, 1);
}

/* collapse: the parent of @p seq and the mask of @p seq in the parent.
 * Returns 0 or EINVAL, as expand.
 */
static int
debruijn_plugin_collapse (struct mcp_slot            *slot,
                          struct debruijn_wide const *seq,
                          unsigned                    order)
{
	struct debruijn_wide parent;
	uint64_t mask;
	if (debruijn_plugin_parent(&parent, &mask, seq, order))
		return EINVAL;
	struct pipe_field const fields[] = {
		debruijn_plugin_seq(&parent, order - 1U, PIPE_PREFIX, ' '),
		pipe_number(&mask, 1, 10, 0, 0),
	};
	return mcp_slot_emit(slot, fields, array_size(fields));
}

/* rank: the rank of @p seq. Returns 0 or EINVAL, as expand. */
static int
debruijn_plugin_rank (struct mcp_slot            *slot,
                      struct debruijn_wide const *seq,
                      unsigned                    order)
{
	struct debruijn_wide rank = {};
	unsigned narrow = 0;
	/* The counts of the order 6 are faster with the stored inverse of the
	 * wide library, as in debruijn_plugin_ordered(). */
	int const e = order >= DEBRUIJN_MAX_ORDER ? debruijn_wide_rank(&rank, seq, order)
	                                          : debruijn_rank(&narrow, seq->limb[0], order);
	if (e)
		return e;
	rank.limb[0] += narrow;
	struct pipe_field const field = pipe_number(rank.limb, DEBRUIJN_WIDE_LIMBS, 10, 0, 0);
	return mcp_slot_emit(slot, &field, 1);
}

/* Collapses @p seq of the order @p order, from 2 to 8, down to the root.
 * Stores the sequences on the way in @p seqs, seqs[0] the root and
 * seqs[order - 2] @p seq, and in @p masks[i] the mask of seqs[i + 1] in
 * seqs[i]. Returns 0 or EINVAL.
 */
static int
debruijn_plugin_ancestors (struct debruijn_wide const *seq,
                           unsigned                    order,
                           struct debruijn_wide        seqs[static DEBRUIJN_PLUGIN_DEPTH + 1],
                           uint64_t                    masks[static DEBRUIJN_PLUGIN_DEPTH])
{
	unsigned i = order - DEBRUIJN_MIN_ORDER;
	for (seqs[i] = *seq; i; --i) {
		int const e = debruijn_plugin_parent(&seqs[i - 1], &masks[i - 1], &seqs[i],
		                                     DEBRUIJN_MIN_ORDER + i);
		if (e)
			return e;
	}
	return 0;
}

/* path: the sequences on the way from the root to @p seq, without the
 * root, with a dot between two, each at the width of its order:
 * 17.09af.04653adf. Returns 0 or EINVAL, as expand.
 */
static int
debruijn_plugin_path (struct mcp_slot            *slot,
                      struct debruijn_wide const *seq,
                      unsigned                    order)
{
	struct debruijn_wide seqs[DEBRUIJN_PLUGIN_DEPTH + 1];
	uint64_t masks[DEBRUIJN_PLUGIN_DEPTH];
	if (debruijn_plugin_ancestors(seq, order, seqs, masks))
		return EINVAL;
	struct pipe_field fields[DEBRUIJN_PLUGIN_DEPTH];
	size_t n = 0;
	for (unsigned i = DEBRUIJN_MIN_ORDER + 1; i <= order; ++i)
		fields[n++] = debruijn_plugin_seq(&seqs[i - DEBRUIJN_MIN_ORDER], i, 0,
		                                  i < order ? '.' : 0);
	return mcp_slot_emit(slot, fields, n);
}

/* Stores at @p fields the fields of the address of @p seq of the order
 * @p order: its masks, in @p masks, with a dot between two, none for the
 * root, whose address is empty. Stores their number in @p *n. Returns 0 or
 * EINVAL.
 */
static int
debruijn_plugin_locate (struct debruijn_wide const *seq,
                        unsigned                    order,
                        uint64_t                    masks[static DEBRUIJN_PLUGIN_DEPTH],
                        struct pipe_field          *fields,
                        size_t                     *n)
{
	struct debruijn_wide seqs[DEBRUIJN_PLUGIN_DEPTH + 1];
	int const e = debruijn_plugin_ancestors(seq, order, seqs, masks);
	if (e)
		return e;
	*n = order - DEBRUIJN_MIN_ORDER;
	for (size_t i = 0; i < *n; ++i)
		fields[i] = pipe_number(&masks[i], 1, 10, 0, i + 1 < *n ? '.' : 0);
	return 0;
}

/* address: the address of @p seq. Returns 0 or EINVAL, as expand. */
static int
debruijn_plugin_address_of (struct mcp_slot            *slot,
                            struct debruijn_wide const *seq,
                            unsigned                    order)
{
	uint64_t masks[DEBRUIJN_PLUGIN_DEPTH];
	struct pipe_field fields[DEBRUIJN_PLUGIN_DEPTH];
	size_t n = 0;
	int const e = debruijn_plugin_locate(seq, order, masks, fields, &n);
	return e ? e : mcp_slot_emit(slot, fields, n);
}

/* Writes a row of unrank and ordered to the output of the call in the slot
 * @p arg: @p seq, a space and the address of @p seq, or the root alone.
 * Returns 0, EINVAL or the error of mcp_slot_emit().
 */
static int
debruijn_plugin_row (struct debruijn_wide const *seq,
                     unsigned                    order,
                     void                       *arg)
{
	uint64_t masks[DEBRUIJN_PLUGIN_DEPTH];
	struct pipe_field fields[1 + DEBRUIJN_PLUGIN_DEPTH];
	size_t n = 0;
	int const e = debruijn_plugin_locate(seq, order, masks, fields + 1, &n);
	if (e)
		return e;
	fields[0] = debruijn_plugin_seq(seq, order, PIPE_PREFIX, n ? ' ' : 0);
	return mcp_slot_emit(arg, fields, 1 + n);
}

/* Stores @p seq in the struct debruijn_wide at @p arg: the sequence at a
 * rank, as debruijn_plugin_ordered() emits it.
 */
static int
debruijn_plugin_store (struct debruijn_wide const *seq,
                       unsigned                    order,
                       void                       *arg)
{
	(void)order;
	*(struct debruijn_wide *)arg = *seq;
	return 0;
}

/* children: the children of @p seq from the mask @p first on, at most
 * @p limit of them. Returns 0 or EINVAL, as expand.
 */
static int
debruijn_plugin_children (struct mcp_slot            *slot,
                          struct debruijn_wide const *seq,
                          unsigned                    order,
                          uint64_t                    first,
                          unsigned                    limit)
{
	/* A child of up to order 6 is one limb. */
	bool const narrow = order < DEBRUIJN_MAX_ORDER;
	int e = 0;
	struct debruijn_generator const seed =
		narrow ? debruijn_generator(seq->limb[0], order) : (struct debruijn_generator){};
	struct debruijn_wide_generator const wide =
		narrow ? (struct debruijn_wide_generator){}
		       : debruijn_wide_generator(seq, order, &e);
	if (seed.error | e)
		return EINVAL;
	/* The masks of a seed of order 7 are 2^63. */
	uint64_t const all = debruijn_plugin_masks(order) + 1U;
	uint64_t const end = first < all && limit < all - first ? first + limit : all;
	for (uint64_t mask = first; !e && mask < end; ++mask) {
		struct debruijn_wide child = {};
		e = narrow ? debruijn_generate(&child.limb[0], &seed, (unsigned)mask)
		           : debruijn_wide_generate(&child, &wide, mask);
		struct pipe_field const field = debruijn_plugin_seq(&child, order + 1U, PIPE_PREFIX, 0);
		if (!e)
			e = mcp_slot_emit(slot, &field, 1);
	}
	/* A sequence that made a seed has children. */
	return e == EINVAL ? ENOMEM : e;
}

/* The orders of the tool: X(order). windows and cycles are a switch over
 * the list, with a call of an inline body for each order, as the public
 * functions of debruijn.c are. The compiler makes a copy of the body for
 * each order, in which the bits and the limbs of a sequence are constants,
 * so the copies for the orders 2 to 6 read and write one limb.
 */
#define DEBRUIJN_PLUGIN_ORDER_LIST(X) X(2) X(3) X(4) X(5) X(6) X(7) X(8)
static_assert(DEBRUIJN_MIN_ORDER == 2 && DEBRUIJN_WIDE_MAX_ORDER == 8, "the list of orders");

/* The body of debruijn_plugin_windows() for the order @p order. */
static force_inline int
debruijn_plugin_windows_ (struct mcp_slot            *slot,
                          struct debruijn_wide const *seq,
                          unsigned                    order)
{
	/* A copy that the output cannot change, so that the compiler can
	 * leave its limbs in registers. */
	struct debruijn_wide const copy = *seq;
	unsigned const bits = 1U << order;
	int e = 0;
	for (unsigned index = 0; !e && index < bits; ++index) {
		uint64_t const value = debruijn_wide_window(&copy, order, index);
		struct pipe_field const field = pipe_number(&value, 1, 10, 0, 0);
		e = mcp_slot_emit(slot, &field, 1);
	}
	return e;
}

/* windows: for each bit index of @p seq, from 0, the least significant
 * bit, the value of the @p order bits from the index up
 * (debruijn_wide_window()). The sequence can be in any rotation.
 */
static int
debruijn_plugin_windows (struct mcp_slot            *slot,
                         struct debruijn_wide const *seq,
                         unsigned                    order)
{
	switch (order) {
	#define DEBRUIJN_PLUGIN_CASE(n) case n: return debruijn_plugin_windows_(slot, seq, n);
	DEBRUIJN_PLUGIN_ORDER_LIST(DEBRUIJN_PLUGIN_CASE)
	#undef DEBRUIJN_PLUGIN_CASE
	}
	return 0;
}

/* The body of debruijn_plugin_cycles() for the order @p order. */
static force_inline int
debruijn_plugin_cycles_ (struct mcp_slot            *slot,
                         struct debruijn_wide const *seq,
                         unsigned                    order,
                         unsigned                    rot)
{
	/* A copy that the output cannot change, as in windows. */
	struct debruijn_wide const copy = *seq;
	unsigned const bits = 1U << order;
	/* A set bit of left is an index that is in no cycle yet. A cycle is a
	 * record of its indexes. */
	struct debruijn_wide left;
	numeral_ones(left.limb, DEBRUIJN_WIDE_LIMBS, bits);
	uint64_t indexes[1U << DEBRUIJN_WIDE_MAX_ORDER];
	struct pipe_field fields[1U << DEBRUIJN_WIDE_MAX_ORDER];
	int e = 0;
	for (unsigned limb = 0; !e && limb < (bits + 63U) >> 6U; ) {
		if (!left.limb[limb]) {
			++limb;
			continue;
		}
		/* The smallest index that is in no cycle starts a cycle. */
		unsigned index = limb << 6U | stdc_trailing_zeros(left.limb[limb]);
		size_t n = 0;
		bool more;
		do {
			debruijn_wide_clear(left.limb, index);
			/* The rotation moves the bit index - rot of seq to the bit
			 * index, modulo bits. */
			unsigned const next = debruijn_wide_window(&copy, order,
			                                           (index - rot) & (bits - 1U));
			/* The cycle is complete if the next index is in a cycle
			 * already: it is the index where the cycle started. */
			more = debruijn_wide_test(left.limb, next);
			indexes[n] = index;
			fields[n] = pipe_number(&indexes[n], 1, 10, 0, more ? ' ' : 0);
			++n;
			index = next;
		} while (more);
		e = mcp_slot_emit(slot, fields, n);
	}
	return e;
}

/* cycles: the cycles of the bit indexes of @p seq after a rotation to the
 * left by @p rot bits. Index 0 is the least significant bit. The value of
 * the @p order bits from an index up (debruijn_wide_window()) is the index
 * to read next. Each value of order bits is in the sequence at exactly one
 * index, so the reading returns to the index where it started, and each
 * index is in exactly one cycle. A line of the output is a cycle: the
 * indexes in the order of the reading, from the smallest index that is in
 * no line before it.
 */
static int
debruijn_plugin_cycles (struct mcp_slot            *slot,
                        struct debruijn_wide const *seq,
                        unsigned                    order,
                        unsigned                    rot)
{
	switch (order) {
	#define DEBRUIJN_PLUGIN_CASE(n) case n: return debruijn_plugin_cycles_(slot, seq, n, rot);
	DEBRUIJN_PLUGIN_ORDER_LIST(DEBRUIJN_PLUGIN_CASE)
	#undef DEBRUIJN_PLUGIN_CASE
	}
	return 0;
}

/* Stores the JSON integer @p val in @p *n and returns 0 if it is from 0 to
 * @p max. Otherwise returns EINVAL and leaves @p *n unchanged.
 */
static int
debruijn_plugin_uint (struct json_object const *val,
                      unsigned                  max,
                      unsigned                 *n)
{
	uint64_t value;
	int const e = jb_uint_checked(val, max, &value);
	if (!e)
		*n = (unsigned)value;
	return e;
}

/* Stores the whole number @p val in @p *n and returns 0: a JSON integer
 * from 0, or a string of a number as numeral_read() reads it,
 * without a minus sign. A number of more than 256 bits is stored as
 * 2^256 - 1, which is over the largest value of every argument and past
 * the last row of every list. Otherwise returns EINVAL. The caller refuses
 * a JSON integer over JB_UINT_MAX that is in the range of the argument
 * (debruijn_plugin_cut()).
 */
static int
debruijn_plugin_whole (struct json_object   *val,
                       struct debruijn_wide *n)
{
	*n = (struct debruijn_wide){};
	if (!json_object_is_type(val, json_type_string))
		return jb_uint_checked(val, UINT64_MAX, &n->limb[0]);
	int const e = numeral_read(n->limb, DEBRUIJN_WIDE_LIMBS, &(size_t){0}, jb_view(val), 0, 0);
	if (e != ERANGE)
		return e ? EINVAL : 0;
	numeral_ones(n->limb, DEBRUIJN_WIDE_LIMBS, 64 * DEBRUIJN_WIDE_LIMBS);
	return 0;
}

/* Returns false if the argument @p arg of the arguments @p of of a call is
 * the number that the caller wrote. If the argument is a JSON integer over
 * JB_UINT_MAX, json-c can have cut a larger number (src/jb.h): the function
 * ends the call of @p slot as failed then, and returns true.
 */
static bool
debruijn_plugin_cut (struct mcp_slot           *slot,
                     struct json_object *const *of,
                     enum debruijn_plugin_arg   arg)
{
	static_assert(JB_UINT_MAX == UINT64_C(18446744073709551614), "the text");
	if (jb_uint(of[arg], 0) <= JB_UINT_MAX)
		return false;
	mcp_slot_tellf(slot, TOOL_FAILED, "The %s argument is a JSON integer over "
	               "18446744073709551614. Pass such a number as a string.",
	               debruijn_plugin_arg_names[arg].data);
	return true;
}

/* Reads the argument @p arg of the arguments @p of of a call into @p *n and
 * returns 0, if the argument is a whole number from 0 to @p max, the
 * largest value for the order @p order. Otherwise it ends the call of
 * @p slot as failed with that range, or as debruijn_plugin_cut() does, and
 * returns EINVAL.
 */
static int
debruijn_plugin_upto (struct mcp_slot            *slot,
                      struct json_object *const  *of,
                      enum debruijn_plugin_arg    arg,
                      struct debruijn_wide const *max,
                      unsigned                    order,
                      struct debruijn_wide       *n)
{
	if (!debruijn_plugin_whole(of[arg], n) && !debruijn_plugin_over(n, max))
		return debruijn_plugin_cut(slot, of, arg) ? EINVAL : 0;
	mcp_slot_tellf(slot, TOOL_FAILED, "The %s argument must be a whole number from 0 to %s for "
	               "order %u.", debruijn_plugin_arg_names[arg].data,
	               debruijn_plugin_text(max, 0).text, order);
	return EINVAL;
}

/* Returns the arguments that a call must contain, for an action with the
 * rule @p rule and a call that contains the arguments @p seen: the needs
 * of the rule. If they contain seq, a call that contains addr must
 * contain addr in place of seq, a call that contains input must contain
 * input in place of seq, and a call that contains rank must contain order
 * and rank in place of seq.
 */
static uint64_t
debruijn_plugin_rule_needs (struct debruijn_plugin_rule const *rule,
                            uint64_t                           seen)
{
	uint64_t const needs = rule->needs;
	if (!(needs & A(SEQ)) || !(seen & (A(ADDR) | A(INPUT) | A(RANK))))
		return needs;
	return (needs & ~A(SEQ)) | (seen & A(ADDR) ? A(ADDR) : seen & A(INPUT) ? A(INPUT)
	                                                                       : A(ORDER) | A(RANK));
}

/* Returns the arguments that a call can contain, for an action with the
 * rule @p rule and a call that must contain @p needs: the arguments of
 * @p needs, action and offset, order if @p needs contains seq or input,
 * and first and limit if the cap of the rule is not 0.
 */
static uint64_t
debruijn_plugin_rule_takes (struct debruijn_plugin_rule const *rule,
                            uint64_t                           needs)
{
	return needs | A(ACTION) | A(OFFSET) | (needs & (A(SEQ) | A(INPUT)) ? A(ORDER) : 0) |
	       (rule->cap ? A(FIRST) | A(LIMIT) : 0);
}

/* A call of an action. A call with input keeps it for its later steps. */
struct debruijn_plugin_call {
	struct mcp_slot     *slot;    /* the slot of the call */
	struct debruijn_wide number;  /* the mask of expand or the rot of
	                                 cycles. One that is no whole number
	                                 is 2^256 - 1, over every range. */
	struct debruijn_wide first;   /* the argument first */
	uint32_t             order;   /* the argument order, or 0 */
	uint32_t             limit;   /* the argument limit, or 0 if first or
	                                 limit is no whole number */
	uint64_t             action;  /* enum debruijn_plugin_action */
};

/* Checks the numbers of the call @p c for a sequence of the order @p order:
 * the mask or the rot, first and limit. Order 0 stands for every order of
 * the action, for a call without order whose input can have no line: the
 * range of the mask or the rot of the highest order, which is the widest,
 * and the cap of the rule, which is the largest. Returns 0, or ends the
 * call with a refusal for the line @p line of input, or for the arguments
 * if @p line is 0, and returns EINVAL.
 */
static int
debruijn_plugin_check (struct debruijn_plugin_call const *c,
                       unsigned                           order,
                       uint64_t                           line)
{
	struct debruijn_plugin_rule const *const rule = &debruijn_plugin_rules[c->action];
	struct mcp_slot *const slot = c->slot;
	if (rule->needs & (A(MASK) | A(ROT))) {
		bool const mask = rule->needs & A(MASK);
		unsigned const top = order ? order : rule->high;
		struct debruijn_wide const max = {
			{ mask ? debruijn_plugin_masks(top) : (1U << top) - 1U }
		};
		if (debruijn_plugin_over(&c->number, &max)) {
			char for_order[24] = "";
			if (order)
				(void)util_format(for_order, sizeof for_order, " for order %u", order);
			debruijn_plugin_refuse(slot, line, "The %s argument must be a whole number from "
			                       "0 to %s%s.", mask ? "mask" : "rot",
			                       debruijn_plugin_text(&max, 0).text, for_order);
			return EINVAL;
		}
	}
	unsigned const cap = debruijn_plugin_cap(c->action, order);
	if (rule->cap && (!c->limit || c->limit > cap)) {
		debruijn_plugin_refuse(slot, line, "first must be a whole number from 0, and limit a "
		                       "whole number from 1 to %u.", cap);
		return EINVAL;
	}
	return 0;
}

/* Writes the output of the action of the call @p c for the sequence @p seq
 * of the order @p order, whose rotation that starts with its zero bits is
 * @p normal, from the line @p line of input, or from the arguments if
 * @p line is 0. Returns 0, or ends the call with a refusal and returns
 * EINVAL.
 */
static int
debruijn_plugin_act (struct debruijn_plugin_call *c,
                     struct debruijn_wide const  *seq,
                     struct debruijn_wide const  *normal,
                     unsigned                     order,
                     uint64_t                     line)
{
	struct debruijn_plugin_rule const *const rule = &debruijn_plugin_rules[c->action];
	/* An order that was computed from seq or addr can be outside the
	 * orders of the action. */
	if (!c->order && (order < rule->low || order > rule->high)) {
		debruijn_plugin_refuse(c->slot, line, "0x%s is a sequence of order %u, and %s "
		                       "takes the orders %u to %u.",
		                       debruijn_plugin_text(seq, order).text, order,
		                       debruijn_plugin_action_names[c->action].data, rule->low,
		                       rule->high);
		return EINVAL;
	}
	/* The numbers of a call with order were checked at its start. */
	if (!c->order && debruijn_plugin_check(c, order, line))
		return EINVAL;
	struct mcp_slot *const slot = c->slot;
	int e = 0;
	switch ((enum debruijn_plugin_action)c->action) {
	case DEBRUIJN_PLUGIN_EXPAND:
		e = debruijn_plugin_expand(slot, normal, order, c->number.limb[0]);
		break;
	case DEBRUIJN_PLUGIN_COLLAPSE:
		e = debruijn_plugin_collapse(slot, normal, order);
		break;
	case DEBRUIJN_PLUGIN_PATH:
		e = debruijn_plugin_path(slot, normal, order);
		break;
	case DEBRUIJN_PLUGIN_ADDRESS:
		e = debruijn_plugin_address_of(slot, normal, order);
		break;
	case DEBRUIJN_PLUGIN_CHILDREN:
		/* A mask is under 2^63, so a first of more than 64 bits is past
		 * the last mask, as UINT64_MAX is. */
		e = debruijn_plugin_children(slot, normal, order,
		                             numeral_width(c->first.limb, DEBRUIJN_WIDE_LIMBS) > 64U
		                             ? UINT64_MAX : c->first.limb[0],
		                             c->limit);
		break;
	case DEBRUIJN_PLUGIN_WINDOWS:
		e = debruijn_plugin_windows(slot, seq, order);
		break;
	case DEBRUIJN_PLUGIN_CYCLES:
		e = debruijn_plugin_cycles(slot, seq, order, (unsigned)c->number.limb[0]);
		break;
	case DEBRUIJN_PLUGIN_RANK:
		e = debruijn_plugin_rank(slot, normal, order);
		break;
	case DEBRUIJN_PLUGIN_UNRANK:
	case DEBRUIJN_PLUGIN_ORDERED:
	case DEBRUIJN_PLUGIN_ACTIONS:
		break;
	}
	if (e == EINVAL)
		debruijn_plugin_no_sequence(slot, normal, order, line);
	return e;
}

/* Reads the sequence of the first of the @p n fields at @p fields, the
 * argument seq if @p line is 0, else the record of the line @p line of the
 * input, and writes the output of the action of the call @p call for it.
 * This is the mcp_record_fn of a call with input. Returns 0, the error of
 * mcp_slot_emit(), or EINVAL after it has ended the call with a refusal.
 */
static int
debruijn_plugin_item (void                    *call,
                      struct pipe_field const *fields,
                      size_t                   n,
                      uint64_t                 line)
{
	struct debruijn_plugin_call *const c = call;
	(void)n;
	/* A sequence of order n is 2^n bits long. Without order, the place of
	 * the sign bit of a negative number is unknown. */
	struct debruijn_wide seq = {};
	int const e = pipe_field_number(&fields[0], seq.limb, DEBRUIJN_WIDE_LIMBS, &(size_t){0},
	                                c->order ? 1U << c->order : 0);
	if (e) {
		debruijn_plugin_no_number(c->slot, e, line);
		return EINVAL;
	}
	unsigned const order = c->order ? c->order : debruijn_plugin_order(&seq);
	struct debruijn_wide normal = seq;
	if (order < DEBRUIJN_MIN_ORDER || debruijn_plugin_normalize(&normal, order)) {
		debruijn_plugin_no_sequence(c->slot, &seq, order, line);
		return EINVAL;
	}
	return debruijn_plugin_act(c, &seq, &normal, order, line);
}

/* The step() of the kind: the next lines of the call in @p slot. */
static void
debruijn_plugin_step (struct mcp_slot *slot)
{
	void **own = mcp_slot_own(slot);
	struct debruijn_plugin_call *const c = own ? *own : nullptr;
	/* The step can run on an idle loop, with another slot (TOOL_AWAY). */
	if (c) {
		c->slot = slot;
		(void)mcp_slot_records(slot, debruijn_plugin_item, c);
	}
}

/* The drop() of the kind: frees the call of @p slot. */
static void
debruijn_plugin_drop (struct mcp_slot *slot)
{
	void **own = mcp_slot_own(slot);
	if (!own || !*own)
		return;
	struct debruijn_plugin_call *c = *own;
	free(c);
	*own = nullptr;
}

/* Returns the definition of debruijn as a new reference, or nullptr if
 * json-c cannot allocate memory. Its _meta.askai.takes lists the arguments
 * that each action takes, for the completion of clients: a set for each
 * form of the sequence of the action.
 */
static struct json_object *
debruijn_plugin_definition (void const *service)
{
	(void)service;
	static_assert(DEBRUIJN_PLUGIN_LIMIT == 64, "the default limit in the description");
	/* A call that contains seq, addr or rank, for each form of a sequence. */
	static uint64_t const seen[] = { A(SEQ), A(INPUT), A(ADDR), A(RANK) };
	struct jb_form forms[array_size(seen) * DEBRUIJN_PLUGIN_ACTIONS];
	size_t n = 0;
	for (size_t i = 0; i < DEBRUIJN_PLUGIN_ACTIONS; ++i) {
		struct debruijn_plugin_rule const *const rule = &debruijn_plugin_rules[i];
		/* An action is in one set of arguments, or in one set for each
		 * form if its rule lists seq. */
		size_t const sets = rule->needs & A(SEQ) ? array_size(seen) : 1;
		for (size_t form = 0; form < sets; ++form) {
			uint64_t const needs = debruijn_plugin_rule_needs(rule, seen[form]);
			forms[n++] = (struct jb_form){
				.args   = debruijn_plugin_rule_takes(rule, needs) & ~A(ACTION),
				.action = i,
			};
		}
	}
	struct json_object *takes = jb_takes(debruijn_plugin_action_names, debruijn_plugin_arg_names,
	                                     forms, n);
	struct json_object *def = json_tokener_parse(
		"{\"name\":\"debruijn\",\"title\":\"De Bruijn sequences\","
		"\"description\":\"Binary de Bruijn sequences of the orders 2 to 8. A sequence of "
		"order n is 2^n bits long and starts with n zero bits. Every value of n bits is "
		"in the sequence once, also across the end. An output sequence of order n is 0x "
		"and 2^n/4 hexadecimal digits, such as 0x09af for order 4. The sequence 0x3 of "
		"order 2 is the root of a tree. A sequence of order n from 2 to 7 is the parent "
		"of one sequence of order n+1 for each mask: 2, 8, 128, 32768, 2^31 and 2^63 "
		"children for the orders 2 to 7. The address of a sequence is the masks on the "
		"way from the root, such as 1.7.127.32767. The masks 0 lead to the numerically "
		"first sequence of each order and the largest masks to the last. The rank of a "
		"sequence is the zero-based position among the sequences of the same order, "
		"sorted as unsigned numbers. Pass the sequence of an action as seq, as addr, as "
		"order and rank, or in input. rank, mask, rot and first are whole numbers: JSON "
		"integers, "
		"or strings in the notation of seq, which a number from 2^53 on should be and "
		"one from 2^64 - 1 on must be. The output is the result alone.\","
		"\"annotations\":{\"readOnlyHint\":true,\"openWorldHint\":false}}");
	/* The schema is a string literal of its own. The translation limits of
	 * C require a compiler to accept a literal of 4095 bytes and no more,
	 * and -Wpedantic warns of a longer one. */
	def = jb_set_or_free(def, "inputSchema", json_tokener_parse(
		"{\"type\":\"object\",\"properties\":{"
		"\"action\":{\"type\":\"string\",\"enum\":["
		XL_JOIN(",", ",", DEBRUIJN_PLUGIN_ACTION_LIST(XL_JSON)) "],\"description\":"
		"\"expand: the child of the sequence for mask. collapse: the parent of the "
		"sequence and the mask of the sequence in the parent, as 0x0f65 127. path: the "
		"sequences on the way from the root to the sequence, without the root, in "
		"hexadecimal without 0x, as 1d.0f65.07dcd629.03f79d71b4cb0a89. address: the "
		"address of the sequence. children: the children of the sequence from the mask "
		"first on, at most limit, one on a line. windows: the subsequence at each index "
		"from 0, one on a line. Index 0 is the least significant bit, and the "
		"subsequence at index i is the value of the bits i to i+order-1, bit i the "
		"lowest, with bit 0 after the top bit. 0x09af: 15, 7, 11, 5 and so on. cycles: "
		"rotates the sequence left by rot bits. The subsequence at an index is the next "
		"index to read. One cycle of indexes on a line, in reading order, each cycle "
		"from the smallest index in no earlier line. 0x09af with rot 0: 0 15 14 12, "
		"then 1 7 3 5 13 8 9 4 10 2 11, then 6. "
		"rank: the rank of the sequence, in decimal. unrank: the sequence at rank in "
		"order, a space and the address of the sequence in decimal (the sequence alone "
		"for order 2). ordered: the same rows in ascending order from rank first on, at "
		"most limit rows.\"},"
		"\"seq\":{\"type\":\"string\",\"description\":\"The sequence as a number of up "
		"to 256 bits, in the notation that strtoll() reads with the base 0 but without "
		"a + sign: hexadecimal after 0x, such as 0x09af, binary after 0b, octal after "
		"0, else decimal. A negative number needs order and stands for the two's "
		"complement of the number in 2^order bits. seq can be a rotation of a sequence, "
		"such as 0x9af0 for 0x09af. windows and cycles read the rotation unchanged. The "
		"other actions first rotate seq to start with the zero bits.\"},"
		"\"input\":{\"type\":\"string\",\"description\":\"Lines that start with a "
		"sequence as for seq, in place of seq, such as the output of children. The text "
		"up to the first space or tab of a line is the sequence, and a line without text "
		"is skipped. The output is the outputs for the sequences in line order.\"},"
		"\"order\":{\"type\":\"integer\",\"minimum\":2,\"maximum\":8,\"description\":"
		"\"The order: 2 to 7 for expand and children, 3 to 8 for collapse, path and "
		"address, 2 to 8 for the other actions. With seq, order is optional: a sequence "
		"of order n in any rotation is 2^n - n to 2^n bits wide, and the default order "
		"is the smallest n with 2^n at least the bit width of seq.\"},"
		"\"addr\":{\"type\":\"string\",\"description\":\"The sequence as an address, in "
		"place of seq: 1 to 6 masks with a dot between two, each a number as for seq. A "
		"prefix on the first mask is the base of all masks, as in "
		"0b1.110.1010101.111110000011111. The masks are 1, 3, 7, 15, 31 and 63 bits "
		"wide, in this order. A negative mask stands for the two's complement of the "
		"number in the bits of the mask, so -1 is the largest mask. The root 0x3 is no "
		"address: pass it as seq, or as order 2 and rank 0.\"},"
		"\"rank\":{\"type\":[\"integer\",\"string\"],\"description\":\"The sequence as a "
		"rank in order, in place of seq: less than 1, 2, 16, 2048, 67108864, 2^57 or "
		"2^120 for the orders 2 to 8.\"},"
		"\"mask\":{\"type\":[\"integer\",\"string\"],\"description\":\"For expand: at "
		"most 1, 7, 127, 32767, 2^31 - 1 and 2^63 - 1 for the orders 2 to 7.\"},"
		"\"rot\":{\"type\":[\"integer\",\"string\"],\"description\":\"For cycles: the "
		"number of bits to rotate the sequence left, from 0 to 2^order - 1.\"},"
		"\"first\":{\"type\":[\"integer\",\"string\"],\"default\":0,\"description\":"
		"\"For children: the first mask. For ordered: the first rank (empty past end).\"},"
		"\"limit\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":32768,\"default\":64,"
		"\"description\":\"Maximum rows: up to 256 for ordered. For children up to "
		"32768 for the orders 2 to 5, 8192 for order 6 and 4096 for order 7.\"},"
		"\"offset\":{\"type\":\"integer\",\"minimum\":0,\"description\":\""
		TOOL_OFFSET_ABOUT "\"}},"
		"\"required\":[\"action\"],\"additionalProperties\":false}"));
	return jb_set_takes(def, takes);
}

/* Starts a call of debruijn in @p slot with the arguments @p args: checks
 * the arguments of the action, reads the sequence from the form of it in
 * the call, and runs the action, which ends the call.
 */
static void
debruijn_plugin_start (struct mcp_slot    *slot,
                       struct json_object *args)
{
	if (!slot)
		return;
	struct json_object *of[DEBRUIJN_PLUGIN_ARGS] = {};
	uint64_t seen = 0;
	struct cstr_view other = {};
	if (args && !json_object_is_type(args, json_type_object)) {
		mcp_slot_tell(slot, CSTR_VIEW("The arguments must be a JSON object."), TOOL_FAILED);
		return;
	}
	int const refusal = jb_args(args, debruijn_plugin_arg_names, DEBRUIJN_PLUGIN_ARGS,
	                            UINT64_MAX, of, &seen, &other);
	if (refusal) {
		mcp_slot_tellf(slot, TOOL_FAILED, refusal == ENODATA ? JB_NULL_TEXT
		               : "%.*s is not an argument of the tool.", (int)other.len, other.data);
		return;
	}
	/* The records of a pipe are the input, as the argument input is. */
	if (mcp_slot_piped(slot))
		seen |= A(INPUT);
	size_t const action = cstr_view_index(debruijn_plugin_action_names, DEBRUIJN_PLUGIN_ACTIONS,
	                                      jb_view(of[DEBRUIJN_PLUGIN_ARG_ACTION]));
	if (action == DEBRUIJN_PLUGIN_ACTIONS) {
		static struct cstr_view const actions = CSTR_VIEW_INIT(
			"The action argument must be one of: "
			XL_JOIN(", ", ", ", DEBRUIJN_PLUGIN_ACTION_LIST(XL_TEXT)) ".");
		mcp_slot_tell(slot, actions, TOOL_FAILED);
		return;
	}
	struct debruijn_plugin_rule const *const rule = &debruijn_plugin_rules[action];
	char const *const name = debruijn_plugin_action_names[action].data;
	if ((rule->needs & A(SEQ)) &&
	    stdc_count_ones(seen & (A(SEQ) | A(INPUT) | A(ADDR) | A(RANK))) > 1) {
		mcp_slot_tellf(slot, TOOL_FAILED, "%s takes one form of the sequence: seq, input, "
		               "addr, or order and rank.", name);
		return;
	}
	uint64_t const needs = debruijn_plugin_rule_needs(rule, seen);
	uint64_t const takes = debruijn_plugin_rule_takes(rule, needs);
	uint64_t const wrong = (needs & ~seen) | (seen & ~takes);
	if (wrong) {
		unsigned const arg = stdc_trailing_zeros(wrong);
		mcp_slot_tellf(slot, TOOL_FAILED, needs >> arg & 1 ? "%s needs the argument %s."
		                                                    : "%s takes no argument %s.",
		               name, debruijn_plugin_arg_names[arg].data);
		return;
	}
	unsigned order = 0;
	bool const given = seen & A(ORDER);
	if (given && (debruijn_plugin_uint(of[DEBRUIJN_PLUGIN_ARG_ORDER], rule->high, &order) ||
	              order < rule->low)) {
		mcp_slot_tellf(slot, TOOL_FAILED, "The order argument must be a whole number from "
		               "%u to %u for %s.", rule->low, rule->high, name);
		return;
	}
	/* The numbers of the action. debruijn_plugin_check() compares them
	 * with the ranges of the order of each sequence. */
	struct debruijn_plugin_call c = {
		.slot   = slot,
		.order  = order,
		.limit  = DEBRUIJN_PLUGIN_LIMIT,
		.action = action,
	};
	enum debruijn_plugin_arg const arg = needs & A(MASK) ? DEBRUIJN_PLUGIN_ARG_MASK
	                                                     : DEBRUIJN_PLUGIN_ARG_ROT;
	if ((needs & (A(MASK) | A(ROT))) && debruijn_plugin_whole(of[arg], &c.number))
		numeral_ones(c.number.limb, DEBRUIJN_WIDE_LIMBS, 64 * DEBRUIJN_WIDE_LIMBS);
	if ((seen & A(LIMIT)) && debruijn_plugin_uint(of[DEBRUIJN_PLUGIN_ARG_LIMIT], rule->cap,
	                                              &c.limit))
		c.limit = 0;
	if ((seen & A(FIRST)) && debruijn_plugin_whole(of[DEBRUIJN_PLUGIN_ARG_FIRST], &c.first))
		c.limit = 0;
	if (mcp_slot_offset(slot, args))
		return;
	/* first as a JSON integer that json-c can have cut is refused now. The
	 * other numbers are checked now for the order of the call, or for every
	 * order of the action if the call has input but no order, as the input
	 * can have no line. Each sequence checks them again with its own
	 * order. */
	if (debruijn_plugin_cut(slot, of, DEBRUIJN_PLUGIN_ARG_FIRST) ||
	    ((given || (needs & A(INPUT))) && debruijn_plugin_check(&c, order, 0)))
		return;
	if (needs & A(INPUT)) {
		struct debruijn_plugin_call *const call = malloc(sizeof *call);
		if (!call) {
			mcp_slot_fail(slot, ENOMEM);
			return;
		}
		*call = c;
		*mcp_slot_own(slot) = call;
		if (mcp_slot_records(slot, debruijn_plugin_item, call))
			(void)mcp_slot_park(slot);
		return;
	}
	if (needs & A(SEQ)) {
		struct pipe_field const field = pipe_text(jb_view(of[DEBRUIJN_PLUGIN_ARG_SEQ]), 0);
		debruijn_plugin_end(slot, debruijn_plugin_item(&c, &field, 1, 0));
		return;
	}
	/* normal is the sequence of addr, or the sequence at rank. */
	struct debruijn_wide normal = {};
	if (needs & A(ADDR)) {
		/* The masks of addr lead from the root to the sequence. */
		uint64_t masks[DEBRUIJN_PLUGIN_DEPTH];
		unsigned n;
		int e = debruijn_plugin_address(jb_view(of[DEBRUIJN_PLUGIN_ARG_ADDR]), masks, &n);
		normal.limb[0] = DEBRUIJN_ROOT_SEED;
		for (unsigned i = 0; !e && i < n; ++i)
			e = debruijn_plugin_child(&normal, &normal, DEBRUIJN_MIN_ORDER + i, masks[i]);
		if (e) {
			static struct cstr_view const text = CSTR_VIEW_INIT(
				"The addr argument must be 1 to 6 masks with a dot between two, such "
				"as 1.7.127.32767. The masks are at most 1, 7, 127, 32767, 2147483647 "
				"and 9223372036854775807, in this order.");
			mcp_slot_tell(slot, text, TOOL_FAILED);
			return;
		}
		order = DEBRUIJN_MIN_ORDER + n;
	} else if (needs & A(RANK)) {
		/* The call contains order, which is from low to high of the rule. */
		struct debruijn_wide const last = debruijn_plugin_ranks(order);
		struct debruijn_wide rank;
		if (debruijn_plugin_upto(slot, of, DEBRUIJN_PLUGIN_ARG_RANK, &last, order, &rank))
			return;
		/* rank prints the argument rank and reads no sequence. */
		if (action == DEBRUIJN_PLUGIN_RANK) {
			struct pipe_field const field = pipe_number(rank.limb, DEBRUIJN_WIDE_LIMBS,
			                                            10, 0, 0);
			debruijn_plugin_end(slot, mcp_slot_emit(slot, &field, 1));
			return;
		}
		int const e = debruijn_plugin_ordered(order, &rank, 1, debruijn_plugin_store, &normal);
		if (e) {
			mcp_slot_fail(slot, e);
			return;
		}
		if (action == DEBRUIJN_PLUGIN_UNRANK) {
			debruijn_plugin_end(slot, debruijn_plugin_row(&normal, order, slot));
			return;
		}
	} else {
		/* ordered, the one action without a sequence. */
		debruijn_plugin_end(slot, debruijn_plugin_ordered(order, &c.first, c.limit,
		                                                  debruijn_plugin_row, slot));
		return;
	}
	debruijn_plugin_end(slot, debruijn_plugin_act(&c, &normal, &normal, order, 0));
}

#undef A

struct plugin const askai_plugin = {
	.tools = {
		{
			.definition = debruijn_plugin_definition,
			.start = debruijn_plugin_start,
			.step = debruijn_plugin_step,
			.drop = debruijn_plugin_drop,
			.flags = TOOL_LENT | TOOL_PAGED | TOOL_AWAY,
		},
	},
};
