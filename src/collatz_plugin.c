/** @file collatz_plugin.c
 *
 * A plugin with one tool, collatz, that prints the groups of 1 bits in
 * the numbers of a Collatz sequence and the events at the gaps between
 * the groups. src/collatz.h defines a group, the image of a group, and
 * the events free, touch and carry, and src/collatz.c reads them from
 * the limbs of a number.
 *
 * A step multiplies an odd number by 3, adds 1, and removes the 0 bits at
 * the low end of the product. The count of those bits is the halvings of
 * the step. The steps are numbered from 0, and the number of step t is the
 * number that step t multiplies. A sequence ends at the number 1. With
 * the argument triple, a step multiplies by 3 and adds nothing, and the
 * sequence never ends.
 *
 * The output of an action is its result and nothing else, as the output of
 * a calculator:
 *
 * - sums: the number of steps, the halvings, and the sum of each count of
 *   COLLATZ_TALLY_LIST() up to relay over the numbers of the steps, a name
 *   and a number on a line. These are the lines of the program collatz.c.
 * - table: a line for each step: the step, the counts of its number up to
 *   relay and the halvings, with a tab between two, or the columns that
 *   the argument columns lists.
 * - groups: a line for each group of the number of each step: the step,
 *   the position of the lowest bit, the length, c if a carry enters the
 *   group and - if none does, the gap above the group, and the event at
 *   that gap, or - at the top group.
 * - rows: the number of each step in binary, and then the number after the
 *   last step. The highest 0 bit of a gap is printed as t for a touch and
 *   as c for a carry.
 * - images: for each step the row of the number, two rows with the images
 *   of its groups, the product, and an empty line. Then the number after
 *   the last step.
 * - number: the numbers of the steps of the output, one on a line, in the
 *   base of the argument base, 16 by default. The default of steps is 1.
 * - profile: a name and a value on a line, for the steps of the output:
 *   the 0 bits that were removed from n, the first step, the number of
 *   steps, whether the last number is 1, the halvings, the sum of every
 *   count, three counts of the first number and of the number after the
 *   last step, the largest number, the first step whose number is less
 *   than the first number, and the first steps whose halvings are tame
 *   and protected (collatz_plugin_call_profile()).
 * - chains: a line for each kind and length of a chain that the numbers of
 *   the steps contain, with the count of those chains
 *   (collatz_plugin_call_chains()).
 * - sweep: a line for each record of the argument stat over the sequences
 *   of a range of odd numbers: the number and its value
 *   (collatz_plugin_call_record()).
 * - cylinders: a line for each leaf of the tree of a word, which
 *   src/collatz_word.h defines (collatz_plugin_call_leaf()).
 * - levels: a line for each level of the tree of a word: the count and the
 *   share of the open words of each number of steps
 *   (collatz_plugin_call_level()).
 *
 * cylinders and levels compute no sequence: a call contains the argument
 * word in place of a number.
 *
 * The lines of table, groups, chains and sweep, and of number in the base
 * 2, 10 or 16, are records (mcp_slot_emit() of src/mcp.h): askai prints
 * them as the lines, and in a pipeline the next call reads their numbers
 * as numbers (src/pipeline.h).
 *
 * The output starts at the step first and ends after steps steps. The
 * steps before first are computed and not printed. The output of cylinders
 * and of levels starts at the line first and ends after count lines.
 *
 * The number of a call is the argument n, or a pseudorandom number of the
 * length bits (collatz_plugin_random()). n is a JSON integer of at most
 * JB_UINT_MAX, or a string in the notation that strtoll() reads with the
 * base 0, without a sign (collatz_plugin_call_parse()). The 0 bits at the
 * low end of n are removed before step 0.
 *
 * The number of a call is at most COLLATZ_PLUGIN_BITS bits long. A number
 * of its sequence is at most twice as long, or COLLATZ_PLUGIN_LONGEST bits
 * if that is more (collatz_plugin_call_read()). A call fails at the step
 * whose number is longer, and at the step where the output grows past
 * TOOL_OUTPUT_MAX. The limbs of the numbers of a call grow with them
 * (collatz_plugin_call_room()).
 *
 * A call computes its sequence in slices. start() runs a first slice of
 * COLLATZ_PLUGIN_FIRST nanoseconds, which is enough for the sequence of a
 * number of up to about 100 bits. If the output is not complete then, the
 * call parks, and each step() of the kind runs a slice of
 * COLLATZ_PLUGIN_SLICE nanoseconds. A slice ends between two steps of the
 * sequence, or between two leaves or two levels of a tree, so it can be
 * longer by the time of one step, of one leaf or of one level. Those
 * times are in the comments of collatz_plugin_call_print(),
 * collatz_plugin_call_leaves() and collatz_plugin_call_levels(). The
 * memory of a call is one struct collatz_plugin_call, the limbs of its
 * numbers, and for rows and images the two rows, for chains the counts of
 * the chains, for profile and sweep the tape (src/collatz_tape.h), for
 * sweep its state, for cylinders and levels the tree, and for levels the
 * counts of the open words. The plugin defines no options and creates no
 * instances. check_collatz (tests/askai.py) runs it.
 */
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include <json-c/json.h>

#include "clk.h"
#include "collatz.h"
#include "collatz_tape.h"
#include "collatz_word.h"
#include "compat.h"
#include "jb.h"
#include "numeral.h"
#include "plugin.h"
#include "plugin_out.h"
#include "util.h"
#include "xlist.h"

PLUGIN_MANIFEST(.name = "collatz", .tools = { "collatz" });

static_assert(GMP_NUMB_BITS == 64
              && _Generic((mp_limb_t)0, uint64_t: true, default: false),
              "the limbs of libgmp are the uint64_t limbs of numeral.h");

enum {
	/* bits of the number of a call, at most: of the argument n, and the
	 * largest value of the argument bits. A number of 2^24 bits is 2 MiB
	 * in each of the five numbers of a call. */
	COLLATZ_PLUGIN_BITS    = 1 << 24,
	/* bits of a number of a sequence, at most, if twice the bits of the
	 * number of the call are less. The sequence of the number of k 1
	 * bits grows to 2 * 3^(k-1) - 1, which is less than 1.59 k + 1 bits
	 * long. */
	COLLATZ_PLUGIN_LONGEST = 1 << 17,
	/* columns of a line of table, at most */
	COLLATZ_PLUGIN_COLUMNS = 16,
	/* bytes of the name of a line of profile, with the spaces after it */
	COLLATZ_PLUGIN_NAME    = 14,
	/* the counts of sums and of the columns of table without the
	 * argument columns: the counts of the program collatz.c */
	COLLATZ_PLUGIN_COUNTS  = COLLATZ_TALLY_RELAY + 1,
	/* columns of a row, at most: the four rows of a step of images are
	 * less than half of the bytes that a step of the loop can copy */
	COLLATZ_PLUGIN_WIDTH   = LOOP_STEP_COPY / 8 - 2,
	/* the spacing of protected words, at most (collatz_tape.h) */
	COLLATZ_PLUGIN_SPACING = 1 << 16,
	/* the numbers of a sweep, at most */
	COLLATZ_PLUGIN_RANGE   = 1000000000,
	/* the first leaf of the output of cylinders, at most: the call
	 * passes the leaves before it one by one, a thousand million of
	 * them in about 20 seconds */
	COLLATZ_PLUGIN_PASSED  = 1000000000,
	/* the largest base of the output of number, with the digits 0 to 9
	 * and a to z */
	COLLATZ_PLUGIN_BASE    = 36,
	/* nanoseconds of a slice in step(): TASK_SLICE_NS of src/task.h */
	COLLATZ_PLUGIN_SLICE   = 250000,
	/* nanoseconds of the slice in start(), which runs in the step of the
	 * loop that reads the request */
	COLLATZ_PLUGIN_FIRST   = 50000,
};
static_assert(COLLATZ_PLUGIN_BITS == 16777216
              && COLLATZ_PLUGIN_LONGEST == 131072
              && JB_UINT_MAX == UINT64_C(18446744073709551614)
              && COLLATZ_PLUGIN_COLUMNS == 16, "the texts of the tool");
static_assert(COLLATZ_WORD_STEPS == 2048 && COLLATZ_WORD_BITS == 4096,
              "the texts of the tool");
/* g tame steps make a number more than 2^(0.3349 g - 0.75) times as large,
 * and the cap of a tape needs at most 1.25 g + 3 bits at a step
 * (collatz_tape.h). A number of a sequence is at most twice as long as a
 * number of COLLATZ_PLUGIN_BITS bits, and a call fails at a longer number,
 * before the cap is too long. */
static_assert(((2 * (uint64_t)COLLATZ_PLUGIN_BITS + 1) * 100 / 33 + 1)
              * 5 / 4 + 3 <= COLLATZ_TAPE_BITS
              && COLLATZ_PLUGIN_LONGEST <= 2 * COLLATZ_PLUGIN_BITS
              && COLLATZ_PLUGIN_SPACING == 65536 && COLLATZ_PLUGIN_BASE == 36
              && COLLATZ_PLUGIN_RANGE == 1000000000,
              "the cap of the tame start of a tape, and the texts");

/* The arguments of the tool: X(ID, name). */
#define COLLATZ_PLUGIN_ARG_LIST(X) \
        X(ACTION, "action")        \
        X(N,      "n")             \
        X(BITS,   "bits")          \
        X(SEED,   "seed")          \
        X(RUNS,   "runs")          \
        X(LOW,    "low")           \
        X(WORD,   "word")          \
        X(REPEAT, "repeat")        \
        X(DEPTH,  "depth")         \
        X(TRIPLE, "triple")        \
        X(FIRST,  "first")         \
        X(STEPS,  "steps")         \
        X(COUNT,  "count")         \
        X(ABS,    "abs")           \
        X(COLUMNS, "columns")      \
        X(SPACING, "spacing")      \
        X(BASE,   "base")          \
        X(STAT,   "stat")          \
        X(OFFSET, "offset")

#define COLLATZ_PLUGIN_ARG_ENUM(id, ...) COLLATZ_PLUGIN_ARG_##id,
enum collatz_plugin_arg : uint8_t {
	COLLATZ_PLUGIN_ARG_LIST(COLLATZ_PLUGIN_ARG_ENUM)
	COLLATZ_PLUGIN_ARGS,
};
#undef COLLATZ_PLUGIN_ARG_ENUM

static struct cstr_view const collatz_plugin_arg_names[] = {
	COLLATZ_PLUGIN_ARG_LIST(XL_VIEW)
};

/* The bit of the argument @p id in a set of arguments. */
#define A(id) (UINT32_C(1) << COLLATZ_PLUGIN_ARG_##id)

enum : uint32_t {
	/* The arguments that a call of every action can contain. */
	COLLATZ_PLUGIN_COMMON   = A(ACTION) | A(FIRST) | A(OFFSET),
	/* The arguments that a call of an action of a sequence can contain
	 * beside its number. */
	COLLATZ_PLUGIN_SEQUENCE = A(LOW),
	/* The arguments of a pseudorandom number, in place of n. */
	COLLATZ_PLUGIN_RANDOM   = A(BITS) | A(SEED) | A(RUNS),
	/* The arguments whose values are true or false. */
	COLLATZ_PLUGIN_TOGGLES  = A(RUNS) | A(TRIPLE) | A(ABS),
};

/* The actions of the tool: X(ID, name, more). more is the arguments that
 * a call of the action can contain beside COLLATZ_PLUGIN_COMMON. A(N) in
 * more is an action of sequences: a call contains a number, as n or as the
 * arguments of a pseudorandom number, and can contain
 * COLLATZ_PLUGIN_SEQUENCE. The number of a call of sweep is the first
 * number of its range.
 */
#define COLLATZ_PLUGIN_ACTION_LIST(X)                              \
        X(SUMS,      "sums",      A(N) | A(TRIPLE) | A(STEPS))     \
        X(TABLE,     "table",     A(N) | A(TRIPLE) | A(STEPS)      \
                                  | A(COLUMNS))                    \
        X(GROUPS,    "groups",    A(N) | A(TRIPLE) | A(STEPS)      \
                                  | A(ABS))                        \
        X(ROWS,      "rows",      A(N) | A(TRIPLE) | A(STEPS)      \
                                  | A(ABS))                        \
        X(IMAGES,    "images",    A(N) | A(TRIPLE) | A(STEPS)      \
                                  | A(ABS))                        \
        X(NUMBER,    "number",    A(N) | A(TRIPLE) | A(STEPS)      \
                                  | A(BASE))                       \
        X(PROFILE,   "profile",   A(N) | A(TRIPLE) | A(STEPS)      \
                                  | A(SPACING))                    \
        X(CHAINS,    "chains",    A(N) | A(TRIPLE) | A(STEPS))     \
        X(SWEEP,     "sweep",     A(N) | A(COUNT) | A(STAT)        \
                                  | A(SPACING))                    \
        X(CYLINDERS, "cylinders", A(WORD) | A(REPEAT) | A(DEPTH)   \
                                  | A(COUNT))                      \
        X(LEVELS,    "levels",    A(WORD) | A(REPEAT) | A(DEPTH)   \
                                  | A(COUNT))

#define COLLATZ_PLUGIN_ACTION_ENUM(id, ...) COLLATZ_PLUGIN_##id,
enum collatz_plugin_action : uint32_t {
	COLLATZ_PLUGIN_ACTION_LIST(COLLATZ_PLUGIN_ACTION_ENUM)
	COLLATZ_PLUGIN_ACTIONS,
};
#undef COLLATZ_PLUGIN_ACTION_ENUM

static struct cstr_view const collatz_plugin_action_names[] = {
	COLLATZ_PLUGIN_ACTION_LIST(XL_VIEW)
};

#define COLLATZ_PLUGIN_ACTION_MORE(id, name, more) (more),
static uint32_t const collatz_plugin_more[] = {
	COLLATZ_PLUGIN_ACTION_LIST(COLLATZ_PLUGIN_ACTION_MORE)
};
#undef COLLATZ_PLUGIN_ACTION_MORE

/* The columns of table: X(ID, name). The columns between step and
 * halvings are the counts of a number, in the order of enum collatz_tally.
 */
#define COLLATZ_PLUGIN_COLUMN_LIST(X) \
        X(STEP,     "step")           \
        COLLATZ_TALLY_LIST(X)         \
        X(HALVINGS, "halvings")

static struct cstr_view const collatz_plugin_column_names[] = {
	COLLATZ_PLUGIN_COLUMN_LIST(XL_VIEW)
};

enum {
	COLLATZ_PLUGIN_COLUMN_STEP     = 0,
	/* the place of the counts of a number in the columns */
	COLLATZ_PLUGIN_COLUMN_TALLY    = 1,
	COLLATZ_PLUGIN_COLUMN_HALVINGS = COLLATZ_TALLIES + 1,
	/* an entry of the columns of a call that is no column */
	COLLATZ_PLUGIN_COLUMN_NONE     = UINT8_MAX,
};
static_assert(array_size(collatz_plugin_column_names) == COLLATZ_TALLIES + 2,
              "a column for the step, for each count and for the halvings");

/* The names of the counts of a number. The name of an event is the name
 * of the count of the event.
 */
static struct cstr_view const *const collatz_plugin_names =
	collatz_plugin_column_names + COLLATZ_PLUGIN_COLUMN_TALLY;

/* The kinds of a chain, for the action chains: a chain is at the low end
 * of the number or above it, and a carry enters the chain or none does.
 * The lines of chains are in the order of the kinds.
 */
enum {
	COLLATZ_PLUGIN_CHAIN_PLAIN = 1,  /* bit: no carry enters */
	COLLATZ_PLUGIN_CHAIN_INNER = 2,  /* bit: above the low end */
	COLLATZ_PLUGIN_CHAIN_KINDS = 4,
};

/* The values of a number for sweep: X(ID, name). */
#define COLLATZ_PLUGIN_STAT_LIST(X) \
        X(STEPS,     "steps")       \
        X(DESCENT,   "descent")     \
        X(PEAK,      "peak")        \
        X(TAME,      "tame")        \
        X(PROTECTED, "protected")

#define COLLATZ_PLUGIN_STAT_ENUM(id, ...) COLLATZ_PLUGIN_STAT_##id,
enum collatz_plugin_stat : uint64_t {
	COLLATZ_PLUGIN_STAT_LIST(COLLATZ_PLUGIN_STAT_ENUM)
	COLLATZ_PLUGIN_STATS,
};
#undef COLLATZ_PLUGIN_STAT_ENUM

static struct cstr_view const collatz_plugin_stat_names[] = {
	COLLATZ_PLUGIN_STAT_LIST(XL_VIEW)
};

/* Writes @p n in decimal and a tab into the bytes before @p end. Returns
 * the place of the first digit.
 */
static inline char *
collatz_plugin_field (char     *end,
                      uint64_t  n)
{
	*--end = '\t';
	return end - util_decimal(end, n, 0).len;
}

/* Appends @p count copies of the binary digits @p unit to a number that
 * is read from its lowest bit: to the limbs at @p n, above the @p *pos
 * bits that are read, or to no limbs if @p n is nullptr. Adds the number
 * of the appended bits to @p *pos, up to COLLATZ_PLUGIN_BITS + 1. Returns
 * 0, EINVAL if @p unit is empty or contains a byte that is no binary
 * digit, or ERANGE if a 1 bit is above the COLLATZ_PLUGIN_BITS lowest
 * bits.
 *
 * The work is a step for each byte of @p unit, and for a unit with a
 * 1 bit a step for each bit up to the limit and for the bits of one copy
 * more: the first 1 bit above the limit ends the loop.
 */
static int
collatz_plugin_parse_copies (struct cstr_view  unit,
                             uint64_t          count,
                             mp_limb_t        *n,
                             uint64_t         *pos)
{
	enum { MOST = COLLATZ_PLUGIN_BITS };
	bool ones = false;

	if (!unit.len)
		return EINVAL;
	for (size_t k = 0; k < unit.len; ++k) {
		if ((unit.data[k] | 1) != '1')
			return EINVAL;
		if (unit.data[k] == '1')
			ones = true;
	}

	if (!ones) {
		/* The copies fill the room that is left if they are longer,
		 * and else their product is exact. */
		uint64_t const room = MOST + 1 - *pos;

		*pos += count > room / unit.len ? room : count * unit.len;
		return 0;
	}
	/* The count of the bits stops at MOST + 1. */
	while (count--)
		for (size_t k = unit.len; k--; *pos += *pos <= MOST) {
			if (unit.data[k] != '1')
				continue;
			if (*pos >= MOST)
				return ERANGE;
			if (n)
				n[*pos / GMP_NUMB_BITS] |=
					(mp_limb_t)1 << *pos % GMP_NUMB_BITS;
		}
	return 0;
}

/* Reads the binary notation @p text of a number into the limbs at @p n,
 * which are zero, or only reads the notation if @p n is nullptr. The
 * notation is items, the highest bits first, and spaces can be between
 * two items. An item is a binary digit, or binary digits in parentheses.
 * A ^ and a decimal count after an item is that many copies of the item:
 * 1^3 0 (10)^2 is the bits 11101010. The count is every decimal digit
 * after the ^, so 1^21 is 21 copies. Stores the number of bits of the
 * notation in @p *bits, with the 0 bits at its high end, or
 * COLLATZ_PLUGIN_BITS + 1 for a longer notation. Returns the number of
 * limbs, which is 0 for the number 0 and without @p n. Stores 0 in @p *e,
 * EINVAL for a text that is no such notation, or ERANGE if a 1 bit is
 * above the COLLATZ_PLUGIN_BITS lowest bits.
 *
 * The text is read from its end, where the lowest bits are. The work is
 * two passes over the text at most, and the work of
 * collatz_plugin_parse_copies() for each item.
 */
static mp_size_t
collatz_plugin_parse_binary (struct cstr_view  text,
                             mp_limb_t        *n,
                             uint64_t         *bits,
                             int              *e)
{
	uint64_t pos = 0;     /* the bits that are read */
	size_t i = text.len;  /* the bytes of text that are not read */

	*bits = 0;
	*e = EINVAL;
	if (!i || text.data[0] == ' ' || text.data[i - 1] == ' ')
		return 0;
	while (i) {
		if (text.data[i - 1] == ' ') {
			--i;
			continue;
		}

		/* The decimal digits at the end of the bytes are a count if
		 * a ^ is before them. If not, they are binary digits. */
		size_t from = i;
		uint64_t count = 1;

		while (from && isdigit((unsigned char)text.data[from - 1]))
			--from;
		if (from < i && from && text.data[from - 1] == '^') {
			count = 0;
			for (size_t k = from;
			     k < i && count <= COLLATZ_PLUGIN_BITS; ++k)
				count = count * 10
				        + (uint64_t)(text.data[k] - '0');
			i = from - 1;
			if (!count || !i)
				return 0;

			/* The item before the ^ is the digits in parentheses
			 * that end here, or one digit. The last digit of a
			 * count is no item: 1^21^3 is no notation. */
			from = i;
			if (text.data[i - 1] != ')') {
				size_t digits = --from;

				while (digits && isdigit((unsigned char)
				                         text.data[digits - 1]))
					--digits;
				if (digits && text.data[digits - 1] == '^')
					return 0;
			}
		}

		size_t to = i;

		if (from == i) {
			if (text.data[i - 1] != ')')
				return 0;
			to = i - 1;
			from = to;
			while (from && (text.data[from - 1] | 1) == '1')
				--from;
			if (!from || text.data[from - 1] != '(')
				return 0;
			i = from - 1;
		} else {
			i = from;
		}
		*e = collatz_plugin_parse_copies(
			cstr_view_n(text.data + from, to - from), count, n,
			&pos);
		if (*e)
			return 0;
		*e = EINVAL;
	}
	*bits = pos;
	*e = 0;
	if (!n)
		return 0;

	mp_size_t limbs = (mp_size_t)((pos < COLLATZ_PLUGIN_BITS
	                               ? pos : COLLATZ_PLUGIN_BITS)
	                              + GMP_NUMB_BITS - 1) / GMP_NUMB_BITS;

	while (limbs && !n[limbs - 1])
		--limbs;
	return limbs;
}

/* Returns the next number of the generator whose state is @p *state:
 * SplitMix64 of Steele, Lea and Flood.
 */
static uint64_t
collatz_plugin_next (uint64_t *state)
{
	uint64_t z = *state += UINT64_C(0x9e3779b97f4a7c15);

	z = (z ^ z >> 30U) * UINT64_C(0xbf58476d1ce4e5b9);
	z = (z ^ z >> 27U) * UINT64_C(0x94d049bb133111eb);
	return z ^ z >> 31U;
}

/* Sets the @p len bits of the limbs at @p n from the bit @p pos up. */
static void
collatz_plugin_ones (mp_limb_t *n,
                     uint64_t   pos,
                     uint64_t   len)
{
	while (len) {
		unsigned const at = pos % GMP_NUMB_BITS;
		uint64_t const room = GMP_NUMB_BITS - at;
		uint64_t const part = len < room ? len : room;

		n[pos / GMP_NUMB_BITS] |=
			~(mp_limb_t)0 >> (GMP_NUMB_BITS - part) << at;
		pos += part;
		len -= part;
	}
}

/* Stores a pseudorandom odd number of @p bits bits, from 1 to
 * COLLATZ_PLUGIN_BITS, in the limbs at @p n, which are zero. Returns the
 * number of limbs. The number is the same for the same @p bits, @p seed
 * and @p runs. Without @p runs, each bit between the highest and the
 * lowest is a bit of the generator. With @p runs, the number is runs of
 * 1 bits and of 0 bits in turn from the highest bit down, similar to the
 * numbers of mpz_rrandomb() of libgmp: the length of each run is a number
 * of the generator from 1 to the longest length, and the longest length
 * is all, a half, a third or a quarter of the bits.
 */
static mp_size_t
collatz_plugin_random (mp_limb_t *n,
                       uint64_t   bits,
                       uint64_t   seed,
                       bool       runs)
{
	mp_size_t const limbs =
		(mp_size_t)((bits + GMP_NUMB_BITS - 1) / GMP_NUMB_BITS);
	unsigned const top = (bits - 1) % GMP_NUMB_BITS;
	uint64_t state = seed;

	if (!runs) {
		for (mp_size_t i = 0; i < limbs; ++i)
			n[i] = collatz_plugin_next(&state);
		n[limbs - 1] &= ~(mp_limb_t)0 >> (GMP_NUMB_BITS - 1 - top);
	} else {
		uint64_t const part =
			bits / (1 + collatz_plugin_next(&state) % 4);
		uint64_t const longest = part ? part : 1;
		bool ones = true;

		for (uint64_t pos = bits; pos; ones = !ones) {
			uint64_t const run =
				1 + collatz_plugin_next(&state) % longest;
			uint64_t const len = run < pos ? run : pos;

			pos -= len;
			if (ones)
				collatz_plugin_ones(n, pos, len);
		}
	}
	n[limbs - 1] |= (mp_limb_t)1 << top;
	n[0] |= 1;
	return limbs;
}

/* A place in a sequence: a number of the sequence, and the steps before
 * the number.
 */
struct collatz_plugin_at {
	/* The step of the number: the multiplications before the number.
	 * For cylinders and levels, the number of the next line. */
	uint64_t  t;
	/* In a call with abs, the halvings that move the bits of the number
	 * to the left in the output: for groups the halvings of the steps
	 * before the number, and for rows and images the halvings from the
	 * first step of the output to the number. Else 0. */
	uint64_t  shift;
	mp_size_t limbs;  /* the limbs of the number */
};

/* What the next slice of a call does first. */
enum collatz_plugin_phase : uint32_t {
	/* multiplies the numbers of the steps before first, without output */
	COLLATZ_PLUGIN_PHASE_SEEK,
	/* multiplies the numbers of the rows, for the width of the rows */
	COLLATZ_PLUGIN_PHASE_MEASURE,
	/* appends the output of each step, and multiplies the number */
	COLLATZ_PLUGIN_PHASE_PRINT,
	/* for cylinders: appends the line of each leaf of the tree */
	COLLATZ_PLUGIN_PHASE_LEAVES,
	/* for levels: appends the line of each level of the tree */
	COLLATZ_PLUGIN_PHASE_LEVELS,
	/* for sweep: the steps of the sequence of each number of the range,
	 * and the line of each record */
	COLLATZ_PLUGIN_PHASE_SWEEP,
	/* for number: appends the number of each step, and multiplies it */
	COLLATZ_PLUGIN_PHASE_NUMBERS,
	/* the output is complete */
	COLLATZ_PLUGIN_PHASE_DONE,
};

/* The state of a call of sweep: the scan of its range. The number of the
 * range whose sequence the call computes is in copy of the call.
 */
struct collatz_plugin_scan {
	/* The numbers of the range whose value is not known, that number
	 * among them. */
	uint64_t                 left;
	uint64_t                 found;      /* records so far */
	uint64_t                 best;       /* the value of the last record */
	mp_size_t                top_limbs;  /* limbs of top of the call */
	enum collatz_plugin_stat stat;
};

/* A call, from start() to drop(). The pointer that mcp_slot_own() returns
 * for the call points to it.
 */
struct collatz_plugin_call {
	struct loop                *loop;
	/* Two rows of width + 1 bytes for rows and images, else nullptr. */
	char                       *rows;
	/* The digits that collatz_plugin_call_radix() writes, in room for
	 * digits_room bytes, which grows to the longest number, or nullptr. */
	unsigned char              *digits;
	size_t                      digits_room;
	/* For chains: lengths rows, and the row of a length is the count of
	 * the chains of that length of each kind. Else nullptr. */
	uint64_t                  (*chains)[COLLATZ_PLUGIN_CHAIN_KINDS];
	size_t                      lengths;
	/* For cylinders and levels: the tree of the word of the call. Else
	 * nullptr. */
	struct collatz_word_tree   *tree;
	/* For levels: the levels of tree. Else nullptr. */
	struct collatz_word_levels *levels;
	/* For profile: the tape of the steps of the output. For sweep: the
	 * tape of the sequence of the number in copy. Else nullptr. */
	struct collatz_tape        *tape;
	/* For sweep: its state. Else nullptr. */
	struct collatz_plugin_scan *scan;
	/* The numbers of the call, each in room limbs. */
	union {
		struct {
			/* The number of the sequence at the place at. */
			mp_limb_t *n;
			/* The product of the last multiplication of n. */
			mp_limb_t *m;
			/* For rows, images, profile and sweep: a copy of the
			 * number at the place from. */
			mp_limb_t *copy;
			/* For profile and sweep: the largest number of the
			 * output so far. */
			mp_limb_t *peak;
			/* For sweep by peak: the value of the last record. */
			mp_limb_t *top;
		};
		mp_limb_t *numbers[5];
	};
	/* The first step of the output, and the step after its last step.
	 * For cylinders and levels, the first line and the line after the
	 * last one, where the lines of the whole output are numbered from
	 * 0. */
	uint64_t                    first;
	uint64_t                    end;
	uint64_t                    width;    /* columns of the widest row */
	uint64_t                    low;      /* the 0 bits that were removed
	                                         from the low end of n */
	uint64_t                    halvings; /* of the steps of the output */
	uint64_t                    written;  /* the bytes of the output */
	/* bits of a number of the sequence, at most */
	uint64_t                    longest;
	/* For chains: the next line of collatz_plugin_call_chained(). */
	uint64_t                    chained;
	/* The sums of the counts of the numbers of the steps of the output. */
	uint64_t                    total[COLLATZ_TALLIES];
	/* For profile and sweep: the step of the largest number of the output
	 * so far, and the limbs of that number in peak. */
	uint64_t                    peak_step;
	mp_size_t                   peak_limbs;
	/* For profile and sweep: the first step after from.t whose number is
	 * less than the number at the place from, or UINT64_MAX before that
	 * step. */
	uint64_t                    descent;
	/* For groups: the group of the next line of the number of the step,
	 * or a group of length 0 before its first line. */
	struct collatz_group        group;
	struct collatz_step         s;        /* of n, in the phase print */
	struct collatz_step         start;    /* of the number at the place
	                                         from */
	struct collatz_plugin_at    at;       /* the place of n */
	struct collatz_plugin_at    from;     /* the place where the output
	                                         starts */
	mp_size_t                   product;  /* the limbs of m */
	/* The limbs of each number of numbers, more than the limbs of n. */
	mp_size_t                   room;
	/* The arguments of COLLATZ_PLUGIN_TOGGLES that are true, as bits of
	 * A(). */
	uint32_t                    on;
	uint32_t                    base;     /* of the output of number */
	enum collatz_plugin_action  action;
	enum collatz_plugin_phase   phase;
	/* The columns of a line of table, as places in
	 * collatz_plugin_column_names. The entries after the last column are
	 * COLLATZ_PLUGIN_COLUMN_NONE. */
	uint8_t                     columns[COLLATZ_PLUGIN_COLUMNS];
	struct plugin_out           out;
};
static_assert(offsetof(struct collatz_plugin_call, top)
              - offsetof(struct collatz_plugin_call, n)
              == 4 * sizeof (mp_limb_t *),
              "the numbers of a call are the entries of numbers");

/* Returns a new call of the action @p action in @p slot. The output of
 * the call is the steps from @p first to the step before @p end, @p on is
 * the arguments of COLLATZ_PLUGIN_TOGGLES that are true, @p base is the
 * base of the output of number, and @p columns is the
 * COLLATZ_PLUGIN_COLUMNS columns of a line of table. The new call
 * contains no number: collatz_plugin_call_read() stores the number.
 * Returns nullptr and stores the error number in @p *e if memory runs out,
 * or if @p slot is nullptr.
 */
static struct collatz_plugin_call *
collatz_plugin_call_create (struct mcp_slot            *slot,
                            enum collatz_plugin_action  action,
                            uint32_t                    on,
                            uint32_t                    base,
                            uint64_t                    first,
                            uint64_t                    end,
                            uint8_t const              *columns,
                            int                        *e)
{
	struct loop *const loop = mcp_slot_loop(slot);
	struct collatz_plugin_call *const c =
		loop ? malloc(sizeof *c) : nullptr;

	*e = loop ? ENOMEM : EFAULT;
	if (!c)
		return nullptr;
	*c = (struct collatz_plugin_call){
		.loop    = loop,
		.first   = first,
		.end     = end,
		.descent = UINT64_MAX,
		.on      = on,
		.base    = base,
		.action  = action,
		.out     = plugin_out(slot),
	};
	memcpy(c->columns, columns, sizeof c->columns);
	*e = 0;
	return c;
}

/* Frees the call @p *p_call with its numbers, its rows, its counts of
 * chains, its tape, its scan, its levels and its tree, and sets @p *p_call
 * to nullptr.
 */
static void
collatz_plugin_call_destroy (struct collatz_plugin_call **p_call)
{
	struct collatz_plugin_call *const c = *p_call;

	if (!c)
		return;
	for (size_t i = 0; i < array_size(c->numbers); ++i) {
		free(c->numbers[i]);
		c->numbers[i] = nullptr;
	}
	free(c->rows);
	c->rows = nullptr;
	free(c->digits);
	c->digits = nullptr;
	free(c->chains);
	c->chains = nullptr;
	collatz_tape_fini(c->tape);
	free(c->tape);
	c->tape = nullptr;
	free(c->scan);
	c->scan = nullptr;
	collatz_word_levels_destroy(&c->levels);
	free(c->tree);
	c->tree = nullptr;
	free(c);
	*p_call = nullptr;
}

/* Makes room for @p limbs limbs in each number of @p c: the room doubles,
 * or grows to @p limbs if that is more. The limbs that the room gains are
 * zero. Returns 0, or ENOMEM and leaves c->room as it was.
 */
static int
collatz_plugin_call_room (struct collatz_plugin_call *c,
                          mp_size_t                   limbs)
{
	if (limbs <= c->room)
		return 0;

	mp_size_t const room = limbs > 2 * c->room ? limbs : 2 * c->room;

	for (size_t i = 0; i < array_size(c->numbers); ++i) {
		mp_limb_t *const grown =
			realloc(c->numbers[i], (size_t)room * sizeof *grown);

		if (!grown)
			return ENOMEM;
		mpn_zero(grown + c->room, room - c->room);
		c->numbers[i] = grown;
	}
	c->room = room;
	return 0;
}

/* Appends the @p len bytes at @p text to the output of @p c. The append
 * that makes the output longer than TOOL_OUTPUT_MAX stores EFBIG in
 * c->out.e, and no byte is appended from then on.
 */
static void
collatz_plugin_call_put (struct collatz_plugin_call *c,
                         char const                 *text,
                         size_t                      len)
{
	if (c->out.e)
		return;
	c->written += len;
	if (c->written > TOOL_OUTPUT_MAX)
		c->out.e = EFBIG;
	else
		plugin_out_put(&c->out, text, len);
}

/* Reads the number @p text into c->n of the call @p c, and its limbs into
 * c->at.limbs: digits in the notation that strtoll() reads with the base
 * 0, without a sign, after white space. The digits are hexadecimal after
 * 0x, the binary notation of collatz_plugin_parse_binary() after 0b, octal
 * after 0, and else decimal (numeral_read() of src/numeral.h). Returns 0,
 * EINVAL if @p text is not one such number from its start to its end or
 * the number is 0, ERANGE for a number of more than COLLATZ_PLUGIN_BITS
 * bits, or ENOMEM.
 */
static int
collatz_plugin_call_parse (struct collatz_plugin_call *c,
                           struct cstr_view            text)
{
	while (text.len && isspace((unsigned char)*text.data))
		text = cstr_view_slice(text, 1, SIZE_MAX);

	/* The room is a limb more than the number, for its product. */
	if (text.len > 1 && *text.data == '0' && (text.data[1] | 0x20) == 'b') {
		uint64_t bits = 0;
		int e = 0;

		/* The first pass reads the length of the notation, and the
		 * second one its bits into the room for them. */
		text = cstr_view_slice(text, 2, SIZE_MAX);
		(void)collatz_plugin_parse_binary(text, nullptr, &bits, &e);

		mp_size_t const room = (mp_size_t)bits / GMP_NUMB_BITS + 2;

		if (!e)
			e = collatz_plugin_call_room(c, room);
		if (!e)
			c->at.limbs = collatz_plugin_parse_binary(text, c->n,
			                                          &bits, &e);
		return e ? e : c->at.limbs ? 0 : EINVAL;
	}

	/* A digit is 4 bits at most. */
	size_t const fits = numeral_limbs(text);
	size_t const most = fits < COLLATZ_PLUGIN_BITS / GMP_NUMB_BITS
	                    ? fits : COLLATZ_PLUGIN_BITS / GMP_NUMB_BITS;
	size_t len = 0;
	int e = collatz_plugin_call_room(c, (mp_size_t)most + 1);

	if (!e)
		e = numeral_read(c->n, most, &len, text, 0, 0);
	c->at.limbs = (mp_size_t)len;
	/* numeral_read() refuses a negative number with EDOM. */
	return e == EDOM || (!e && !len) ? EINVAL : e;
}

/* Appends the record of the @p n fields at @p fields to the output of
 * @p c: askai prints it as a line, or passes it to the next call of a
 * pipeline (mcp_slot_emit()). An error is stored in c->out.e, as for
 * collatz_plugin_call_put(), and no record is appended from then on.
 */
static void
collatz_plugin_call_emit (struct collatz_plugin_call *c,
                          struct pipe_field const    *fields,
                          size_t                      n)
{
	if (!c->out.e)
		c->out.e = mcp_slot_emit(c->out.slot, fields, n);
}

/* Puts the bits of the argument @p low below the number of the call
 * @p c: the number is shifted left by the length of @p low, and @p low is
 * added. @p low is a string of the binary notation of
 * collatz_plugin_parse_binary() after 0b, and the 0 bits at its high end
 * are bits of its length. Returns 0, EILSEQ if @p low is no such string,
 * E2BIG if the number is longer than COLLATZ_PLUGIN_BITS bits with
 * @p low, or ENOMEM.
 */
static int
collatz_plugin_call_below (struct collatz_plugin_call *c,
                           struct json_object         *low)
{
	struct cstr_view const text = jb_view(low);
	uint64_t bits = 0;
	int e = EINVAL;

	if (text.len < 2 || text.data[0] != '0' || (text.data[1] | 0x20) != 'b')
		return EILSEQ;

	/* The first pass reads the length of low, and the second one its
	 * bits into c->m, which is zero before the first multiplication. */
	struct cstr_view const digits = cstr_view_slice(text, 2, SIZE_MAX);

	(void)collatz_plugin_parse_binary(digits, nullptr, &bits, &e);
	if (e == EINVAL)
		return EILSEQ;
	if (e || bits > COLLATZ_PLUGIN_BITS - collatz_bits(c->n, c->at.limbs))
		return E2BIG;

	mp_size_t const skip = (mp_size_t)(bits / GMP_NUMB_BITS);
	unsigned const shift = bits % GMP_NUMB_BITS;

	/* The number moves up by skip limbs and a part of one, and the room
	 * is a limb more, for its product. */
	e = collatz_plugin_call_room(c, c->at.limbs + skip + 2);
	if (e)
		return e;

	mp_size_t const limbs =
		collatz_plugin_parse_binary(digits, c->m, &bits, &e);

	/* The limbs of the number move up by skip limbs: libgmp shifts and
	 * copies from the highest limb down. */
	if (shift) {
		mp_limb_t const high = mpn_lshift(c->n + skip, c->n,
		                                  c->at.limbs, shift);

		c->n[skip + c->at.limbs] = high;
		if (high)
			++c->at.limbs;
	} else {
		mpn_copyd(c->n + skip, c->n, c->at.limbs);
	}
	c->at.limbs += skip;
	if (skip)
		mpn_zero(c->n, skip);
	for (mp_size_t i = 0; i < limbs; ++i)
		c->n[i] |= c->m[i];
	return 0;
}

/* Stores the number of the call @p c in c->n: the pseudorandom number of
 * @p bits bits for @p seed if @p bits is not 0, and else the argument
 * @p n, a JSON integer or a string of a number. If @p low is not nullptr,
 * its bits are put below the number (collatz_plugin_call_below()). The
 * 0 bits at the low end of the number are removed, and c->low is their
 * count. For sweep, an even number is made odd by adding 1 instead: the
 * first odd number from n on. A number of the sequence is at most twice as
 * long as the number, or COLLATZ_PLUGIN_LONGEST bits if that is more.
 * Returns 0, EINVAL if @p n is no number from 1 or a JSON integer over
 * JB_UINT_MAX, ERANGE if @p n is longer than COLLATZ_PLUGIN_BITS bits,
 * ENOMEM, or the error of @p low.
 */
static int
collatz_plugin_call_read (struct collatz_plugin_call *c,
                          struct json_object         *n,
                          uint64_t                    bits,
                          uint64_t                    seed,
                          struct json_object         *low)
{
	int e = 0;

	/* The room is a limb more than the number, for its product. */
	if (bits) {
		mp_size_t const room = (mp_size_t)bits / GMP_NUMB_BITS + 2;

		e = collatz_plugin_call_room(c, room);
		if (!e)
			c->at.limbs = collatz_plugin_random(c->n, bits, seed,
			                                    c->on & A(RUNS));
	} else if (json_object_is_type(n, json_type_string)) {
		e = collatz_plugin_call_parse(c, jb_view(n));
	} else {
		uint64_t whole = 0;

		if (jb_uint_checked(n, JB_UINT_MAX, &whole) || !whole)
			e = EINVAL;
		else
			e = collatz_plugin_call_room(c, 2);
		if (!e) {
			c->n[0] = whole;
			c->at.limbs = 1;
		}
	}
	if (!e && low)
		e = collatz_plugin_call_below(c, low);
	if (e)
		return e;
	if (c->action == COLLATZ_PLUGIN_SWEEP) {
		c->n[0] |= 1;
	} else {
		c->low = mpn_scan1(c->n, 0);
		c->at.limbs = collatz_shift(c->n, c->n, c->at.limbs, c->low);
	}

	uint64_t const twice = 2 * collatz_bits(c->n, c->at.limbs);

	c->longest = twice > COLLATZ_PLUGIN_LONGEST ? twice
	                                            : COLLATZ_PLUGIN_LONGEST;
	return 0;
}

/* Returns true if the sequence of @p c ends at the number of @p c: the
 * number 1 of a sequence with + 1.
 */
static bool
collatz_plugin_call_one (struct collatz_plugin_call const *c)
{
	return !(c->on & A(TRIPLE)) && c->at.limbs == 1 && c->n[0] == 1;
}

/* Returns true if the number of @p c is the last number before the step
 * @p last: the number of that step, or the number at the end of the
 * sequence.
 */
static bool
collatz_plugin_call_ends (struct collatz_plugin_call const *c,
                          uint64_t                          last)
{
	return c->at.t == last || collatz_plugin_call_one(c);
}

/* Multiplies the number of @p c by 3 and adds 1, or nothing in a call with
 * triple. Stores the product in c->m and the number of its limbs in
 * c->product. Returns the number of 0 bits at the low end of the product.
 */
static uint64_t
collatz_plugin_call_multiply (struct collatz_plugin_call *c)
{
	c->product = collatz_multiply(c->m, c->n, c->at.limbs,
	                              !(c->on & A(TRIPLE)));
	return mpn_scan1(c->m, 0);
}

/* Replaces the number of @p c by the number of the next step: the product
 * in c->m without the @p low 0 bits at its low end, and makes room for the
 * product of the new number. Returns 0, EOVERFLOW if the number is over
 * c->longest bits, and the call ends before it multiplies the number then,
 * or ENOMEM.
 */
static int
collatz_plugin_call_advance (struct collatz_plugin_call *c,
                             uint64_t                    low)
{
	c->at.limbs = collatz_shift(c->n, c->m, c->product, low);
	++c->at.t;
	if (c->on & A(ABS))
		c->at.shift += low;
	if (collatz_bits(c->n, c->at.limbs) > c->longest)
		return EOVERFLOW;
	return collatz_plugin_call_room(c, c->at.limbs + 1);
}

/* Returns the columns of a row of @p c at the place c->at: the row ends
 * at the lowest bit of the number. In a call with abs, that bit is
 * c->at.shift columns left of the last column of the widest row.
 */
static uint64_t
collatz_plugin_call_columns (struct collatz_plugin_call const *c)
{
	return c->width - c->at.shift;
}

/* Writes the @p limbs limbs at @p n in binary into @p row, a row of
 * @p c, with spaces before the highest bit. Returns the place of the
 * lowest bit, which is the last column of the row.
 */
static char *
collatz_plugin_call_binary (struct collatz_plugin_call const *c,
                            char                             *row,
                            mp_srcptr                         n,
                            mp_size_t                         limbs)
{
	uint64_t const bits = collatz_bits(n, limbs);
	uint64_t const spaces = collatz_plugin_call_columns(c) - bits;
	char *to = row + spaces;

	memset(row, ' ', spaces);
	for (uint64_t i = bits; i--; )
		*to++ = (char)('0' + (n[i / GMP_NUMB_BITS]
		                      >> i % GMP_NUMB_BITS & 1U));
	return to - 1;
}

/* Appends the first @p len bytes of @p row and a newline to the output
 * of @p c. The row is longer than @p len bytes: the newline is stored in
 * the row.
 */
static void
collatz_plugin_call_row (struct collatz_plugin_call *c,
                         char                       *row,
                         uint64_t                    len)
{
	row[len] = '\n';
	collatz_plugin_call_put(c, row, len + 1);
}

/* Appends the number of @p c in binary to the output of @p c. The highest
 * 0 bit of a gap is printed as t for a touch and as c for a carry.
 */
static void
collatz_plugin_call_marked (struct collatz_plugin_call *c)
{
	static char const mark[] = {
		[COLLATZ_FREE]  = '0',
		[COLLATZ_TOUCH] = 't',
		[COLLATZ_CARRY] = 'c',
	};
	char *const low = collatz_plugin_call_binary(c, c->rows, c->n,
	                                             c->at.limbs);
	struct collatz_group g = collatz_group(c->n, c->at.limbs,
	                                       !(c->on & A(TRIPLE)));

	for (; g.gap; (void)collatz_group_next(&g, c->n, c->at.limbs))
		*(low - (g.pos + g.len + g.gap - 1)) = mark[g.event];
	collatz_plugin_call_row(c, c->rows, collatz_plugin_call_columns(c));
}

/* Appends to the output of @p c the number of @p c, the images of its
 * groups, the product in c->m, and an empty line. The images of the
 * groups 0, 2, 4 and so on are in one row. Those of the groups 1, 3, 5
 * and so on, and the + 1, are in the next row. The product is the sum of
 * the two rows.
 */
static void
collatz_plugin_call_images (struct collatz_plugin_call *c)
{
	bool const plus = !(c->on & A(TRIPLE));
	uint64_t const columns = collatz_plugin_call_columns(c);
	char *const row[2] = { c->rows, c->rows + c->width + 1 };
	struct collatz_group g = collatz_group(c->n, c->at.limbs, plus);
	unsigned r = 0;

	collatz_plugin_call_marked(c);
	memset(row[0], ' ', columns);
	memset(row[1], ' ', columns);
	if (plus)
		row[1][columns - 1] = '1';
	do {
		char *const low = row[r] + columns - 1 - g.pos;

		low[0] = '1';
		if (g.len == 1) {
			low[-1] = '1';
		} else {
			low[-1] = '0';
			memset(low - g.len + 1, '1', g.len - 2);
			*(low - g.len) = '0';
			*(low - g.len - 1) = '1';
		}
		r ^= 1U;
	} while (collatz_group_next(&g, c->n, c->at.limbs));

	/* A row ends at its last image. */
	for (r = 0; r < 2; ++r) {
		uint64_t len = columns;

		while (len && row[r][len - 1] == ' ')
			--len;
		collatz_plugin_call_row(c, row[r], len);
	}
	(void)collatz_plugin_call_binary(c, row[0], c->m, c->product);
	collatz_plugin_call_row(c, row[0], columns);
	collatz_plugin_call_put(c, "\n", 1);
}

/* Appends a line for each group of the number of @p c to the output of
 * @p c, from the group c->group on, or from the lowest group if its length
 * is 0: the step, the position of the lowest bit, the length, c if a
 * carry enters the group and - if none does, the gap above the group, and
 * the event at that gap, or - at the top group. Returns true once the line
 * of the top group is appended, and c->group has the length 0 again.
 * Returns false before that if the pipe that the call writes into is full
 * or the output failed, with c->group the group of the next line.
 */
static bool
collatz_plugin_call_groups (struct collatz_plugin_call *c)
{
	struct collatz_group *const g = &c->group;

	if (!g->len)
		*g = collatz_group(c->n, c->at.limbs, !(c->on & A(TRIPLE)));
	do {
		uint64_t const pos = c->at.shift + g->pos;
		struct cstr_view const mark = g->carried ? CSTR_VIEW("c")
		                                         : CSTR_VIEW("-");
		struct cstr_view const event =
			g->gap ? collatz_plugin_names[g->event]
			       : CSTR_VIEW("-");
		struct pipe_field const fields[] = {
			pipe_number(&c->at.t, 1, PIPE_DEC, 0, '\t'),
			pipe_number(&pos, 1, PIPE_DEC, 0, '\t'),
			pipe_number(&g->len, 1, PIPE_DEC, 0, '\t'),
			pipe_text(mark, '\t'),
			pipe_number(&g->gap, 1, PIPE_DEC, 0, '\t'),
			pipe_text(event, 0),
		};

		collatz_plugin_call_emit(c, fields, array_size(fields));
		if (!collatz_group_next(g, c->n, c->at.limbs)) {
			g->len = 0;
			return true;
		}
	} while (!c->out.e && !mcp_slot_wait_room(c->out.slot));
	return false;
}

/* Appends the line of table of the step of @p c to the output of @p c:
 * the columns of c->columns, of the step, the counts of the number, and
 * @p low, the halvings.
 */
static void
collatz_plugin_call_table (struct collatz_plugin_call *c,
                           uint64_t                    low)
{
	uint64_t value[array_size(collatz_plugin_column_names)] = {
		[COLLATZ_PLUGIN_COLUMN_STEP]     = c->at.t,
		[COLLATZ_PLUGIN_COLUMN_HALVINGS] = low,
	};
	struct pipe_field fields[COLLATZ_PLUGIN_COLUMNS];
	size_t n = 0;

	memcpy(value + COLLATZ_PLUGIN_COLUMN_TALLY, c->s.tally,
	       sizeof c->s.tally);
	for (; n < sizeof c->columns
	       && c->columns[n] != COLLATZ_PLUGIN_COLUMN_NONE; ++n)
		fields[n] = pipe_number(&value[c->columns[n]], 1, PIPE_DEC, 0,
		                        '\t');
	collatz_plugin_call_emit(c, fields, n);
}

/* Appends the @p limbs limbs at @p n in hexadecimal to the output of
 * @p c, as 0x1b, or as 0x0 for no limbs.
 */
static void
collatz_plugin_call_hex (struct collatz_plugin_call *c,
                         mp_srcptr                   n,
                         mp_size_t                   limbs)
{
	if (!limbs) {
		collatz_plugin_call_put(c, "0x0", 3);
		return;
	}

	/* The zeros above the highest 1 bit of the highest limb are not
	 * printed. */
	size_t skip = stdc_leading_zeros(n[limbs - 1]) / 4U;

	collatz_plugin_call_put(c, "0x", 2);
	for (mp_size_t i = limbs; i--; skip = 0) {
		char digits[GMP_NUMB_BITS / 4];
		mp_limb_t limb = n[i];

		for (size_t k = sizeof digits; k--; limb >>= 4U)
			digits[k] = "0123456789abcdef"[limb & 15U];
		collatz_plugin_call_put(c, digits + skip, sizeof digits - skip);
	}
}

/* Appends the lowest @p bits bits of the @p limbs limbs at @p n in binary
 * to the output of @p c, as 0b0011: @p bits digits, with zeros for the
 * bits above the limbs.
 */
static void
collatz_plugin_call_bits (struct collatz_plugin_call *c,
                          mp_srcptr                   n,
                          mp_size_t                   limbs,
                          uint64_t                    bits)
{
	collatz_plugin_call_put(c, "0b", 2);
	for (mp_size_t i = (mp_size_t)((bits + GMP_NUMB_BITS - 1)
	                               / GMP_NUMB_BITS); i--; ) {
		char digits[GMP_NUMB_BITS];
		mp_limb_t limb = i < limbs ? n[i] : 0;

		/* The digits of the highest limb are the bits of the
		 * number in it. */
		size_t const skip = (uint64_t)(i + 1) * GMP_NUMB_BITS > bits
		                    ? (uint64_t)(i + 1) * GMP_NUMB_BITS - bits
		                    : 0;

		for (size_t k = sizeof digits; k--; limb >>= 1U)
			digits[k] = (char)('0' + (limb & 1U));
		collatz_plugin_call_put(c, digits + skip, sizeof digits - skip);
	}
}

/* Appends the line of the leaf of the tree of @p c to the output of @p c,
 * with a tab between two of:
 *
 * - open or down: down if d > 0 for the word of the leaf.
 * - the steps K of the word.
 * - the bits B of the modulus 2^B of the class of the leaf.
 * - the word: the halvings of its steps with a comma between two, and a +
 *   after the last one if the leaf is the tail of the word. - for the
 *   empty word.
 * - the class: the lowest B bits of each of its numbers, in binary.
 * - b and d of the word in hexadecimal, d with a - if it is negative.
 * - for a leaf with d > 0, the exceptions of the class in hexadecimal with
 *   a comma between two, and = after a number n with T^K(n) = n. - if
 *   the class has none, and for an open leaf.
 *
 * The exceptions are among the numbers of the class up to b / d
 * (collatz_word.h). The numbers of the class are computed from the least
 * one up to the first number over b / d.
 */
static void
collatz_plugin_call_leaf (struct collatz_plugin_call *c)
{
	struct collatz_word_tree const *const t = c->tree;
	struct collatz_word const w = collatz_word_tree_word(t);
	uint32_t const bits = t->tail ? w.halvings : w.halvings + 1;
	char text[2 * (UTIL_DECIMAL + 1)];
	char *at = collatz_plugin_field(text + sizeof text, bits);

	at = collatz_plugin_field(at, w.steps);
	collatz_plugin_call_put(c, t->down ? "down\t" : "open\t", 5);
	collatz_plugin_call_put(c, at, (size_t)(text + sizeof text - at));

	/* The halvings of each step, with a comma after them, or after the
	 * last step a + for a tail and nothing for a word. */
	for (uint32_t i = 0; i < w.steps; ++i) {
		char *const end = text + sizeof text - 1;
		bool const last = i + 1 == w.steps;

		*end = last ? '+' : ',';
		at = end - util_decimal(end, t->word[i], 0).len;
		collatz_plugin_call_put(c, at, (size_t)(end - at));
		if (!last || t->tail)
			collatz_plugin_call_put(c, end, 1);
	}
	if (!w.steps)
		collatz_plugin_call_put(c, "-", 1);
	collatz_plugin_call_put(c, "\t", 1);

	/* c->n and c->m are no numbers of a sequence in a call of
	 * cylinders. The least number of the class is in c->n. */
	mp_size_t limbs = collatz_word_class(&w, t->tail, c->n);

	collatz_plugin_call_bits(c, c->n, limbs, bits);
	collatz_plugin_call_put(c, "\t", 1);
	collatz_plugin_call_hex(c, w.b, w.b_limbs);
	collatz_plugin_call_put(c, "\t", 1);
	if (collatz_word_sign(&w) < 0)
		collatz_plugin_call_put(c, "-", 1);
	collatz_plugin_call_hex(c, c->m, collatz_word_gap(&w, c->m));
	collatz_plugin_call_put(c, "\t", 1);

	mp_size_t const top = bits / GMP_NUMB_BITS;
	mp_limb_t const bit = (mp_limb_t)1 << bits % GMP_NUMB_BITS;
	bool none = true;

	for (unsigned so = 0; t->down && !(so & COLLATZ_WORD_ABOVE); ) {
		so = collatz_word_descent(&w, c->n, limbs);
		if (so & COLLATZ_WORD_KEPT) {
			if (!none)
				collatz_plugin_call_put(c, ",", 1);
			collatz_plugin_call_hex(c, c->n, limbs);
			if (so & COLLATZ_WORD_CYCLE)
				collatz_plugin_call_put(c, "=", 1);
			none = false;
		}

		/* The next number of the class: 2^bits more. */
		while (limbs <= top)
			c->n[limbs++] = 0;
		if (mpn_add_1(c->n + top, c->n + top, limbs - top, bit))
			c->n[limbs++] = 1;
	}
	if (none)
		collatz_plugin_call_put(c, "-", 1);
	collatz_plugin_call_put(c, "\n", 1);
}

/* The phase leaves, for cylinders: moves the tree of @p c to its next
 * leaf, and appends the line of the leaf if it is a leaf of the output.
 * c->at.t is the number of the leaf. Returns 0, or the error of the
 * output.
 *
 * The time of a leaf with its line is under 1 us for a word of 20 steps,
 * 3 us for 100 steps, and from 0.1 ms to 0.3 ms for the longest words:
 * the most for a word of over 2000 steps and over 4000 halvings, whose
 * class is compared with the numbers 2000 steps later. A leaf before the
 * first leaf of the output is not computed, and is passed in 21 ns (Ryzen
 * 9 5950X, clang 23 with -O3).
 */
static int
collatz_plugin_call_leaves (struct collatz_plugin_call *c)
{
	if (c->at.t == c->end || !collatz_word_tree_next(c->tree)) {
		c->phase = COLLATZ_PLUGIN_PHASE_DONE;
		return 0;
	}
	if (c->at.t >= c->first)
		collatz_plugin_call_leaf(c);
	if (c->out.e)
		return c->out.e;
	++c->at.t;
	return 0;
}

/* Appends the @p limbs limbs at @p n to the output of @p c in the base
 * @p base, from 2 to COLLATZ_PLUGIN_BASE, with the digits 0 to 9 and a to
 * z: after 0b in the base 2, after 0 in the base 8 and after 0x in the base
 * 16, as in the notation of n. The limbs are changed if the base is not a
 * power of 2 (mpn_get_str()). The digits are written in c->digits, which
 * the call keeps for the next number. If memory for them runs out,
 * c->out.e is ENOMEM, and no byte is appended from then on.
 */
static void
collatz_plugin_call_radix (struct collatz_plugin_call *c,
                           mp_ptr                      n,
                           mp_size_t                   limbs,
                           uint32_t                    base)
{
	static char const digits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
	static struct cstr_view const notes[] = {
		[2]  = CSTR_VIEW_INIT("0b"),
		[8]  = CSTR_VIEW_INIT("0"),
		[16] = CSTR_VIEW_INIT("0x"),
	};
	static_assert(sizeof digits == COLLATZ_PLUGIN_BASE + 1,
	              "a digit for each value");

	while (limbs && !n[limbs - 1])
		--limbs;
	if (base < array_size(notes))
		collatz_plugin_call_put(c, notes[base].data, notes[base].len);
	if (!limbs) {
		collatz_plugin_call_put(c, "0", 1);
		return;
	}

	/* mpn_get_str() writes the value of each digit, with zeros before
	 * the first one, into room for the digits and one byte more. */
	size_t const room = mpn_sizeinbase(n, limbs, (int)base) + 1;

	if (c->out.e)
		return;
	if (room > c->digits_room) {
		unsigned char *const grown = realloc(c->digits, room);

		if (!grown) {
			c->out.e = ENOMEM;
			return;
		}
		c->digits = grown;
		c->digits_room = room;
	}

	unsigned char *const text = c->digits;
	size_t const len = mpn_get_str(text, (int)base, n, limbs);
	size_t skip = 0;

	while (skip < len - 1 && !text[skip])
		++skip;
	for (size_t i = skip; i < len; ++i)
		text[i] = (unsigned char)digits[text[i]];
	collatz_plugin_call_put(c, (char const *)text + skip, len - skip);
}

/* Appends the line of the level of the levels of @p c to the output of
 * @p c, with a tab between two of:
 *
 * - the steps K of the words of the level.
 * - the count of the open words of K steps.
 * - the share of their classes among the odd numbers as N/2^E, with an
 *   odd N. 0 for a level without words.
 * - the first 12 digits of the share, as 2.98599085117e-3. 0 for a level
 *   without words.
 *
 * The digits are those of the whole number N 10^s / 2^E, for the least s
 * with which it is 12 digits long: N is multiplied by 10 until it is.
 */
static void
collatz_plugin_call_level (struct collatz_plugin_call *c)
{
	/* the least number of 12 digits */
	enum : uint64_t { LEAST = UINT64_C(100000000000) };
	struct collatz_word_levels const *const l = c->levels;
	mp_size_t const at = l->exponent / GMP_NUMB_BITS;
	unsigned const shift = l->exponent % GMP_NUMB_BITS;
	char text[3 * UTIL_DECIMAL];
	char *const end = text + sizeof text - 1;
	char *from = collatz_plugin_field(end, l->steps);
	uint64_t digits = 0;
	uint32_t tens = 11;

	collatz_plugin_call_put(c, from, (size_t)(end - from));

	/* c->n and c->m are no numbers of a sequence in a call of levels:
	 * they are the copies that the divisions and the multiplications
	 * change. */
	mpn_copyi(c->n, l->count, l->width);
	collatz_plugin_call_radix(c, c->n, l->width, 10);
	if (!l->share[0]) {
		collatz_plugin_call_put(c, "\t0\t0\n", 5);
		return;
	}
	collatz_plugin_call_put(c, "\t", 1);
	mpn_copyi(c->n, l->share, l->width);
	collatz_plugin_call_radix(c, c->n, l->width, 10);
	collatz_plugin_call_put(c, "/2^", 3);

	/* The share is under 1, so N 10^11 / 2^E is under 10^11, and the
	 * number of the 12 digits is the first one from 10^11 on. A number
	 * of the levels is two limbs more than N 10^12 (collatz_word.c). */
	mpn_copyi(c->m, l->share, l->width);
	(void)mpn_mul_1(c->m, c->m, l->width, LEAST);
	while (digits < LEAST) {
		(void)mpn_mul_1(c->m, c->m, l->width, 10);
		++tens;
		digits = c->m[at] >> shift;
		if (shift)
			digits |= c->m[at + 1] << (GMP_NUMB_BITS - shift);
	}

	/* From the end of the line: the exponent of 10, which is negative,
	 * the 12 digits with a point after the first one, a tab, and the
	 * exponent of 2. The share is digits / 10^tens. */
	*end = '\n';
	from = end - util_decimal(end, tens - 11, 0).len;
	*--from = '-';
	*--from = 'e';
	from -= util_decimal(from, digits, 0).len + 1;
	from[0] = from[1];
	from[1] = '.';
	from = collatz_plugin_field(from, l->exponent);
	collatz_plugin_call_put(c, from, (size_t)(end + 1 - from));
}

/* The phase levels, for levels: moves the levels of @p c to the next
 * level, and appends the line of the level if it is a line of the output.
 * c->at.t is the number of the line. Returns 0, or the error of the
 * output.
 *
 * The 2048 levels of the tree of the empty word are computed in 0.09 s,
 * and their lines in 0.015 s more: 0.05 ms for a level (Ryzen 9 5950X,
 * clang 23 with -O3).
 */
static int
collatz_plugin_call_levels (struct collatz_plugin_call *c)
{
	if (c->at.t == c->end || !collatz_word_levels_next(c->levels)) {
		c->phase = COLLATZ_PLUGIN_PHASE_DONE;
		return 0;
	}
	if (c->at.t >= c->first)
		collatz_plugin_call_level(c);
	if (c->out.e)
		return c->out.e;
	++c->at.t;
	return 0;
}

/* Stores the tree of the word @p word in the call @p c of cylinders or of
 * levels, and for levels the levels of the tree: @p word is an array of
 * the halvings of each step, or nullptr for the empty word. The word of
 * the tree is @p word written @p repeat times in a row, and the tree is
 * words of up to @p depth steps more. Returns 0,
 * ENOMEM, EDOM if @p word is no array of whole numbers from 1 to
 * COLLATZ_WORD_BITS - 1, or EOVERFLOW if the word is over
 * COLLATZ_WORD_STEPS - @p depth steps or over COLLATZ_WORD_BITS - 1
 * halvings.
 */
static int
collatz_plugin_call_words (struct collatz_plugin_call *c,
                           struct json_object         *word,
                           uint32_t                    repeat,
                           uint32_t                    depth)
{
	uint32_t halvings[COLLATZ_WORD_STEPS];
	size_t const steps = jb_len(word);

	if (word && !json_object_is_type(word, json_type_array))
		return EDOM;
	if (steps > COLLATZ_WORD_STEPS)
		return EOVERFLOW;
	for (size_t i = 0; i < steps; ++i) {
		halvings[i] = (uint32_t)jb_count(jb_at(word, i),
		                                 COLLATZ_WORD_BITS - 1);
		if (!halvings[i])
			return EDOM;
	}
	c->tree = malloc(sizeof *c->tree);
	if (!c->tree)
		return ENOMEM;
	if (collatz_word_tree_init(c->tree, halvings, steps, repeat, depth))
		return EOVERFLOW;

	/* The numbers of a leaf and of a level are in c->n and c->m. */
	int e = collatz_plugin_call_room(c, COLLATZ_WORD_LIMBS);

	if (e)
		return e;
	c->phase = COLLATZ_PLUGIN_PHASE_LEAVES;
	if (c->action != COLLATZ_PLUGIN_LEVELS)
		return 0;
	c->levels = collatz_word_levels_create(c->tree, &e);
	c->phase = COLLATZ_PLUGIN_PHASE_LEVELS;
	return e;
}

/* Stores a tape of no steps, with the spacing @p spacing, in the call
 * @p c. Returns 0, or ENOMEM. A tape of zero bytes has no room for
 * collatz_tape_fini() to free if collatz_tape_init() fails.
 */
static int
collatz_plugin_call_tape (struct collatz_plugin_call *c,
                          uint32_t                    spacing)
{
	c->tape = calloc(1, sizeof *c->tape);
	return c->tape ? collatz_tape_init(c->tape, spacing) : ENOMEM;
}

/* Appends a line of sums or of profile to the output of @p c: @p name in
 * a column of @p column bytes, and @p value, which is at most UTIL_DECIMAL
 * bytes long.
 */
static void
collatz_plugin_call_named (struct collatz_plugin_call *c,
                           size_t                      column,
                           struct cstr_view            name,
                           struct cstr_view            value)
{
	char line[COLLATZ_PLUGIN_NAME + UTIL_DECIMAL + 1];

	memset(line, ' ', column);
	memcpy(line, name.data, name.len);
	memcpy(line + column, value.data, value.len);
	line[column + value.len] = '\n';
	collatz_plugin_call_put(c, line, column + value.len + 1);
}

/* Appends a line of sums or of profile to the output of @p c: @p name in
 * a column of @p column bytes, and @p n.
 */
static void
collatz_plugin_call_sum (struct collatz_plugin_call *c,
                         size_t                      column,
                         struct cstr_view            name,
                         uint64_t                    n)
{
	char digits[UTIL_DECIMAL];

	collatz_plugin_call_named(c, column, name,
	                          util_decimal(digits + sizeof digits, n, 0));
}

/* Appends the lines of sums of @p c to the output of @p c: the steps of
 * the output, the halvings, and the sum of each count of the program
 * collatz.c. With the first step 0, the halvings contain the 0 bits that
 * were removed from n, as the halvings of the program do.
 */
static void
collatz_plugin_call_sums (struct collatz_plugin_call *c)
{
	enum { COLUMN = 10 };

	collatz_plugin_call_sum(c, COLUMN, CSTR_VIEW("steps"),
	                        c->at.t - c->from.t);
	collatz_plugin_call_sum(c, COLUMN, CSTR_VIEW("halvings"),
	                        c->halvings + (c->first ? 0 : c->low));
	for (unsigned i = 0; i < COLLATZ_PLUGIN_COUNTS; ++i)
		collatz_plugin_call_sum(c, COLUMN, collatz_plugin_names[i],
		                        c->total[i]);
}

/* Appends the lines of profile of @p c to the output of @p c, at the
 * number after the last step of the output. A line is a name in a column
 * of COLLATZ_PLUGIN_NAME bytes, and a value:
 *
 * - low: the 0 bits that were removed from the low end of n.
 * - first, steps: the first step of the output, and the number of steps.
 * - stop: one if the number after the last step is 1 in a sequence with
 *   + 1, which ends there, and else steps.
 * - halvings: of the steps of the output.
 * - a line for each count of COLLATZ_TALLY_LIST(): the sum over the
 *   numbers of the steps.
 * - start_bits, start_ones, start_groups: of the number of the first step.
 * - end_bits, end_ones, end_groups: of the number after the last step. It
 *   is the number of the first step of an output that starts there.
 * - peak_bits, peak_step: the bits of the largest number from the first
 *   number to the number after the last step, and the step of that number.
 * - descent: the first step whose number is less than the number of the
 *   first step, or - if no number up to the number after the last step
 *   is.
 * - tame, protected: the first steps of the output whose halvings are tame,
 *   and those that are protected with the spacing of the call
 *   (collatz_tape.h). Each is steps if no step of the output ends it.
 */
static void
collatz_plugin_call_profile (struct collatz_plugin_call *c)
{
	enum { COLUMN = COLLATZ_PLUGIN_NAME };
	static struct cstr_view const counts[][3] = {
		{
			CSTR_VIEW_INIT("start_bits"),
			CSTR_VIEW_INIT("start_ones"),
			CSTR_VIEW_INIT("start_groups"),
		},
		{
			CSTR_VIEW_INIT("end_bits"),
			CSTR_VIEW_INIT("end_ones"),
			CSTR_VIEW_INIT("end_groups"),
		},
	};
	static_assert(COLLATZ_TALLY_BITS == 0 && COLLATZ_TALLY_ONES == 1
	              && COLLATZ_TALLY_GROUPS == 2, "the counts of a number");
	struct collatz_step const *const of[] = { &c->start, &c->s };

	collatz_plugin_call_sum(c, COLUMN, CSTR_VIEW("low"), c->low);
	collatz_plugin_call_sum(c, COLUMN, CSTR_VIEW("first"), c->from.t);
	collatz_plugin_call_sum(c, COLUMN, CSTR_VIEW("steps"),
	                        c->at.t - c->from.t);
	collatz_plugin_call_named(c, COLUMN, CSTR_VIEW("stop"),
	                          collatz_plugin_call_one(c)
	                          ? CSTR_VIEW("one") : CSTR_VIEW("steps"));
	collatz_plugin_call_sum(c, COLUMN, CSTR_VIEW("halvings"), c->halvings);
	for (unsigned i = 0; i < COLLATZ_TALLIES; ++i)
		collatz_plugin_call_sum(c, COLUMN, collatz_plugin_names[i],
		                        c->total[i]);
	for (unsigned k = 0; k < array_size(of); ++k)
		for (unsigned i = 0; i < array_size(counts[k]); ++i)
			collatz_plugin_call_sum(c, COLUMN, counts[k][i],
			                        of[k]->tally[i]);
	collatz_plugin_call_sum(c, COLUMN, CSTR_VIEW("peak_bits"),
	                        collatz_bits(c->peak, c->peak_limbs));
	collatz_plugin_call_sum(c, COLUMN, CSTR_VIEW("peak_step"),
	                        c->peak_step);
	if (c->descent == UINT64_MAX)
		collatz_plugin_call_named(c, COLUMN, CSTR_VIEW("descent"),
		                          CSTR_VIEW("-"));
	else
		collatz_plugin_call_sum(c, COLUMN, CSTR_VIEW("descent"),
		                        c->descent);
	collatz_plugin_call_sum(c, COLUMN, CSTR_VIEW("tame"), c->tape->tame);
	collatz_plugin_call_sum(c, COLUMN, CSTR_VIEW("protected"),
	                        c->tape->spaced);
}

/* Returns a negative number, 0 or a positive number as the @p limbs limbs
 * at @p n are less than, equal to or greater than the @p other_limbs limbs
 * at @p other.
 */
static int
collatz_plugin_cmp (mp_srcptr n,
                    mp_size_t limbs,
                    mp_srcptr other,
                    mp_size_t other_limbs)
{
	if (limbs != other_limbs)
		return limbs < other_limbs ? -1 : 1;
	return mpn_cmp(n, other, limbs);
}

/* For profile and sweep: compares the number of @p c with the largest
 * number of the output so far in c->peak, and with the number of the
 * first step of the output in c->copy.
 */
static void
collatz_plugin_call_compare (struct collatz_plugin_call *c)
{
	if (collatz_plugin_cmp(c->n, c->at.limbs, c->peak, c->peak_limbs) > 0) {
		mpn_copyi(c->peak, c->n, c->at.limbs);
		c->peak_limbs = c->at.limbs;
		c->peak_step = c->at.t;
	}
	if (c->descent == UINT64_MAX
	    && collatz_plugin_cmp(c->n, c->at.limbs, c->copy, c->from.limbs) < 0)
		c->descent = c->at.t;
}

/* For sweep: returns true if the sequence of the number in c->copy is
 * computed as far as its value needs: to the number 1, for descent to the
 * first number under the first one, and for tame and protected to the step
 * that ends them.
 */
static bool
collatz_plugin_call_known (struct collatz_plugin_call const *c)
{
	struct collatz_tape const *const t = c->tape;
	enum collatz_plugin_stat const stat = c->scan->stat;

	return collatz_plugin_call_one(c)
	       || (stat == COLLATZ_PLUGIN_STAT_DESCENT
	           && c->descent != UINT64_MAX)
	       || (stat == COLLATZ_PLUGIN_STAT_TAME && t->tame != t->steps)
	       || (stat == COLLATZ_PLUGIN_STAT_PROTECTED
	           && t->spaced != t->steps);
}

/* For sweep: makes the number of @p c the first number of a sequence, with
 * a copy in c->copy, no step, the largest number so far, no descent and a
 * tape of no steps.
 */
static void
collatz_plugin_call_begin (struct collatz_plugin_call *c)
{
	mpn_copyi(c->copy, c->n, c->at.limbs);
	mpn_copyi(c->peak, c->n, c->at.limbs);
	c->from.limbs = c->at.limbs;
	c->peak_limbs = c->at.limbs;
	c->peak_step = 0;
	c->at.t = 0;
	c->descent = UINT64_MAX;
	collatz_tape_rewind(c->tape);
}

/* For sweep: compares the value of the number in c->copy with the value of
 * the last record, and appends the line of a new record: the number and
 * the value in decimal, with a tab between them. The first number of the
 * range is a record. The records before the argument first are counted
 * and not appended.
 */
static void
collatz_plugin_call_record (struct collatz_plugin_call *c)
{
	struct collatz_plugin_scan *const scan = c->scan;
	uint64_t const value[] = {
		[COLLATZ_PLUGIN_STAT_STEPS]     = c->at.t,
		[COLLATZ_PLUGIN_STAT_DESCENT]   = c->descent == UINT64_MAX
		                                  ? 0 : c->descent,
		[COLLATZ_PLUGIN_STAT_PEAK]      = 0,
		[COLLATZ_PLUGIN_STAT_TAME]      = c->tape->tame,
		[COLLATZ_PLUGIN_STAT_PROTECTED] = c->tape->spaced,
	};
	static_assert(array_size(value) == COLLATZ_PLUGIN_STATS,
	              "a value for each statistic");
	bool const peak = scan->stat == COLLATZ_PLUGIN_STAT_PEAK;

	if (scan->found
	    && (peak ? collatz_plugin_cmp(c->peak, c->peak_limbs, c->top,
	                                  scan->top_limbs) <= 0
	             : value[scan->stat] <= scan->best))
		return;
	if (peak) {
		mpn_copyi(c->top, c->peak, c->peak_limbs);
		scan->top_limbs = c->peak_limbs;
	}
	scan->best = value[scan->stat];
	if (scan->found++ < c->first)
		return;

	struct pipe_field const fields[] = {
		pipe_number(c->copy, (size_t)c->from.limbs, PIPE_DEC, 0, '\t'),
		peak ? pipe_number(c->top, (size_t)scan->top_limbs, PIPE_DEC,
		                   0, 0)
		     : pipe_number(&scan->best, 1, PIPE_DEC, 0, 0),
	};

	collatz_plugin_call_emit(c, fields, array_size(fields));
}

/* The phase sweep: a step of the sequence of the number in c->copy, or once
 * its value is known the line of a record and the next number of the
 * range, 2 more. Returns 0, EOVERFLOW, ENOMEM, or the error of the tape.
 *
 * One call is one step of a sequence, or the end of one sequence and the
 * start of the next. The 500000 odd numbers under 1000000 take 0.6 s for
 * steps and peak, 33 million steps, and 0.06 s for the other values
 * (Ryzen 9 5950X, clang 23 with -O3).
 */
static int
collatz_plugin_call_sweep (struct collatz_plugin_call *c)
{
	if (!collatz_plugin_call_known(c)) {
		uint64_t const low = collatz_plugin_call_multiply(c);
		int e = collatz_plugin_call_advance(c, low);

		if (!e)
			e = collatz_tape_push(c->tape, low);
		if (!e)
			collatz_plugin_call_compare(c);
		return e;
	}
	collatz_plugin_call_record(c);
	if (!--c->scan->left) {
		c->phase = COLLATZ_PLUGIN_PHASE_DONE;
		return 0;
	}

	/* The room is a limb more than every number of the last sequence,
	 * and is made a limb more than the next number. */
	mp_limb_t const high = mpn_add_1(c->n, c->copy, c->from.limbs, 2);

	c->at.limbs = c->from.limbs;
	if (high)
		c->n[c->at.limbs++] = high;

	int const e = collatz_plugin_call_room(c, c->at.limbs + 1);

	if (!e)
		collatz_plugin_call_begin(c);
	return e;
}

/* Stores the scan of a sweep of @p count numbers by the value @p stat in
 * the call @p c, whose number is the first number of the range, with a
 * tape of the spacing @p spacing. Returns 0, or ENOMEM.
 */
static int
collatz_plugin_call_range (struct collatz_plugin_call *c,
                           enum collatz_plugin_stat    stat,
                           uint64_t                    count,
                           uint32_t                    spacing)
{
	int const e = collatz_plugin_call_tape(c, spacing);

	if (e)
		return e;
	c->scan = malloc(sizeof *c->scan);
	if (!c->scan)
		return ENOMEM;
	*c->scan = (struct collatz_plugin_scan){
		.left = count,
		.stat = stat,
	};
	collatz_plugin_call_begin(c);
	c->phase = COLLATZ_PLUGIN_PHASE_SWEEP;
	return 0;
}

/* Adds the chains of the number of @p c to the counts in c->chains. A
 * chain is one group of one bit, or several such groups in a row with a
 * gap of one 0 bit between two: the bits 1 0 1 0 1 and so on. Its length
 * is the number of its groups. A chain ends below a longer group and
 * below a gap of 2 or more bits. If a carry enters the lowest group of a
 * chain, a carry enters each of its groups, and the image of the chain is
 * 0 bits. If none does, the images of its groups are one run of 1 bits.
 * Returns 0, or ENOMEM if the counts cannot grow.
 */
static int
collatz_plugin_call_chains (struct collatz_plugin_call *c)
{
	struct collatz_group g = collatz_group(c->n, c->at.limbs,
	                                       !(c->on & A(TRIPLE)));
	size_t len = 0;
	unsigned kind = 0;

	do {
		if (g.len == 1) {
			/* The lowest group of a chain is the kind of the
			 * chain. */
			if (!len) {
				kind = g.pos ? COLLATZ_PLUGIN_CHAIN_INNER : 0;
				if (!g.carried)
					kind |= COLLATZ_PLUGIN_CHAIN_PLAIN;
			}
			++len;
			if (g.gap == 1)
				continue;
		}
		if (!len)
			continue;

		/* The row of a length is zero before its first chain. */
		size_t const had = c->lengths;

		if (util_grow(c->chains, c->lengths, len + 1))
			return ENOMEM;
		memset(c->chains + had, 0,
		       (c->lengths - had) * sizeof *c->chains);
		++c->chains[len][kind];
		len = 0;
	} while (collatz_group_next(&g, c->n, c->at.limbs));
	return 0;
}

/* Appends the lines of chains of @p c to the output of @p c: a line for
 * each kind and length of a chain that the numbers of the steps contain:
 * bottom for a chain at the low end of a number or inner for a chain above
 * it, c if a carry enters the chain or - if none does, the length, and the
 * count of those chains, with a tab between two. The lines are in the
 * order of the kinds, and then of the lengths. The lines of every kind and
 * length, those of no chains too, are numbered from 0, and the output
 * starts at the line c->chained. Returns true once the last line is
 * appended. Returns false before that if the pipe that the call writes
 * into is full or the output failed, with c->chained the next line.
 */
static bool
collatz_plugin_call_chained (struct collatz_plugin_call *c)
{
	uint64_t const lines = COLLATZ_PLUGIN_CHAIN_KINDS * c->lengths;

	for (; c->chained < lines; ++c->chained) {
		unsigned const kind = (unsigned)(c->chained / c->lengths);
		uint64_t const len = c->chained % c->lengths;

		if (!len || !c->chains[len][kind])
			continue;

		struct cstr_view const where =
			kind & COLLATZ_PLUGIN_CHAIN_INNER ? CSTR_VIEW("inner")
			                                  : CSTR_VIEW("bottom");
		struct cstr_view const mark =
			kind & COLLATZ_PLUGIN_CHAIN_PLAIN ? CSTR_VIEW("-")
			                                  : CSTR_VIEW("c");
		struct pipe_field const fields[] = {
			pipe_text(where, '\t'),
			pipe_text(mark, '\t'),
			pipe_number(&len, 1, PIPE_DEC, 0, '\t'),
			pipe_number(&c->chains[len][kind], 1, PIPE_DEC, 0, 0),
		};

		collatz_plugin_call_emit(c, fields, array_size(fields));
		if (c->out.e || mcp_slot_wait_room(c->out.slot)) {
			++c->chained;
			return false;
		}
	}
	return true;
}

/* Appends the number of @p c to the output of @p c in the base of the
 * call: a record of a number in the base 2, 10 or 16, and else the digits
 * of collatz_plugin_call_radix(), from a copy in c->m, as the number goes
 * on to the next step.
 */
static void
collatz_plugin_call_number (struct collatz_plugin_call *c)
{
	static uint8_t const forms[] = {
		[2] = PIPE_0B, [10] = PIPE_DEC, [16] = PIPE_0X,
	};
	uint8_t const form = c->base < sizeof forms ? forms[c->base]
	                                            : PIPE_TEXT;

	if (form != PIPE_TEXT) {
		struct pipe_field const f =
			pipe_number(c->n, (size_t)c->at.limbs, form, 0, 0);

		collatz_plugin_call_emit(c, &f, 1);
		return;
	}
	mpn_copyi(c->m, c->n, c->at.limbs);
	collatz_plugin_call_radix(c, c->m, c->at.limbs, c->base);
	collatz_plugin_call_put(c, "\n", 1);
}

/* The phase numbers, for number: appends the number of @p c, and
 * multiplies it unless it is the number of the last step of the output or
 * the number 1, which end the output. Returns 0, or EOVERFLOW or ENOMEM of
 * the next step.
 */
static int
collatz_plugin_call_numbers (struct collatz_plugin_call *c)
{
	collatz_plugin_call_number(c);
	if (collatz_plugin_call_one(c) || c->at.t + 1 == c->end) {
		c->phase = COLLATZ_PLUGIN_PHASE_DONE;
		return 0;
	}

	uint64_t const low = collatz_plugin_call_multiply(c);

	return collatz_plugin_call_advance(c, low);
}

/* The phase seek: multiplies the number of @p c once, or starts the output
 * at the number of the step first. If the sequence ends before that step,
 * the output starts at the number 1. Returns 0, or EOVERFLOW.
 */
static int
collatz_plugin_call_seek (struct collatz_plugin_call *c)
{
	if (!collatz_plugin_call_ends(c, c->first)) {
		uint64_t const low = collatz_plugin_call_multiply(c);

		return collatz_plugin_call_advance(c, low);
	}

	switch (c->action) {
	case COLLATZ_PLUGIN_NUMBER:
		c->phase = COLLATZ_PLUGIN_PHASE_NUMBERS;
		break;
	case COLLATZ_PLUGIN_ROWS:
	case COLLATZ_PLUGIN_IMAGES:
		/* The columns of the rows are counted from the first row:
		 * the halvings of the steps before it move no bit of the
		 * output. */
		c->at.shift = 0;
		mpn_copyi(c->copy, c->n, c->at.limbs);
		c->phase = COLLATZ_PLUGIN_PHASE_MEASURE;
		break;
	case COLLATZ_PLUGIN_PROFILE:
		/* The first number is the largest number so far. */
		mpn_copyi(c->copy, c->n, c->at.limbs);
		mpn_copyi(c->peak, c->n, c->at.limbs);
		c->peak_limbs = c->at.limbs;
		c->peak_step = c->at.t;
		[[fallthrough]];
	default:
		c->s = collatz_step(c->n, c->at.limbs, !(c->on & A(TRIPLE)));
		c->start = c->s;
		c->phase = COLLATZ_PLUGIN_PHASE_PRINT;
	}
	c->from = c->at;
	return 0;
}

/* The phase measure, for rows and images: multiplies the number of @p c
 * once, without output, and stores the width of the widest row so far in
 * c->width. At the last number of the output it allocates the rows,
 * returns to the place c->from, and the next phase is print. Returns 0,
 * EOVERFLOW, ENOMEM, or EMSGSIZE if a row is over COLLATZ_PLUGIN_WIDTH
 * columns.
 */
static int
collatz_plugin_call_measure (struct collatz_plugin_call *c)
{
	uint64_t wide = c->at.shift + collatz_bits(c->n, c->at.limbs);

	if (wide > c->width)
		c->width = wide;
	if (!collatz_plugin_call_ends(c, c->end)) {
		uint64_t const low = collatz_plugin_call_multiply(c);

		/* The product is a row of its own only with the images. */
		wide = c->at.shift + collatz_bits(c->m, c->product);
		if (c->action == COLLATZ_PLUGIN_IMAGES && wide > c->width)
			c->width = wide;
		return collatz_plugin_call_advance(c, low);
	}
	if (c->width > COLLATZ_PLUGIN_WIDTH)
		return EMSGSIZE;

	/* A row is followed by a newline. */
	c->rows = calloc(2, c->width + 1);
	if (!c->rows)
		return ENOMEM;
	c->end = c->at.t;
	c->at = c->from;
	mpn_copyi(c->n, c->copy, c->at.limbs);
	c->s = collatz_step(c->n, c->at.limbs, !(c->on & A(TRIPLE)));
	c->phase = COLLATZ_PLUGIN_PHASE_PRINT;
	return 0;
}

/* The phase print: appends the output of the step of @p c and multiplies
 * the number, or appends the end of the output at the last number. The
 * product is compared with the four properties that collatz_step()
 * computed from the groups of the number before it. Returns 0, EOVERFLOW,
 * ENOTRECOVERABLE if the product differs, or the error of the output or
 * of the counts of the step, before the number is multiplied.
 *
 * One call is one step of the sequence, and no slice ends inside it. Its
 * time is the time of collatz_step() and of the output of the step. For a
 * number of 65536 random bits, the time of a step of sums or table is
 * 0.11 ms, of rows 0.26 ms, of chains 0.28 ms, of groups 0.41 ms and of
 * images 0.47 ms (Ryzen 9 5950X, clang 23 and gcc 16 with -O3). The times
 * grow with the length of the number: a step of sums is 1.8 ms for 2^20
 * bits and 33 ms for 2^24 bits, and a step of chains 4.3 ms and 76 ms. A
 * step of the phase seek, which has no output, is 0.015 ms for 2^20 bits
 * and 0.38 ms for 2^24 bits (clang 23 with -O3).
 */
static int
collatz_plugin_call_print (struct collatz_plugin_call *c)
{
	if (collatz_plugin_call_ends(c, c->end)) {
		switch (c->action) {
		case COLLATZ_PLUGIN_SUMS:
			collatz_plugin_call_sums(c);
			break;
		case COLLATZ_PLUGIN_ROWS:
		case COLLATZ_PLUGIN_IMAGES:
			(void)collatz_plugin_call_binary(c, c->rows, c->n,
			                                 c->at.limbs);
			collatz_plugin_call_row(c, c->rows,
			                        collatz_plugin_call_columns(c));
			break;
		case COLLATZ_PLUGIN_PROFILE:
			collatz_plugin_call_profile(c);
			break;
		case COLLATZ_PLUGIN_CHAINS:
			if (!collatz_plugin_call_chained(c))
				return c->out.e;
			break;
		default:
			break;
		}
		c->phase = COLLATZ_PLUGIN_PHASE_DONE;
		return 0;
	}

	/* The lines of groups need no product, and come a part at a time
	 * while the pipe that the call writes into is full. */
	if (c->action == COLLATZ_PLUGIN_GROUPS
	    && !collatz_plugin_call_groups(c))
		return c->out.e;

	uint64_t const low = collatz_plugin_call_multiply(c);
	int e = 0;

	switch (c->action) {
	case COLLATZ_PLUGIN_TABLE:
		collatz_plugin_call_table(c, low);
		break;
	case COLLATZ_PLUGIN_ROWS:
		collatz_plugin_call_marked(c);
		break;
	case COLLATZ_PLUGIN_IMAGES:
		collatz_plugin_call_images(c);
		break;
	case COLLATZ_PLUGIN_CHAINS:
		e = collatz_plugin_call_chains(c);
		break;
	default:
		break;
	}
	if (!e)
		e = c->out.e;
	if (e)
		return e;
	for (unsigned i = 0; i < COLLATZ_TALLIES; ++i)
		c->total[i] += c->s.tally[i];
	c->halvings += low;
	e = collatz_plugin_call_advance(c, low);
	if (!e && c->tape)
		e = collatz_tape_push(c->tape, low);
	if (e)
		return e;

	struct collatz_step const next = collatz_step(c->n, c->at.limbs,
	                                              !(c->on & A(TRIPLE)));

	if (!collatz_step_agrees(&c->s, &next, low))
		return ENOTRECOVERABLE;
	c->s = next;
	if (c->action == COLLATZ_PLUGIN_PROFILE)
		collatz_plugin_call_compare(c);
	return 0;
}

/* Ends the call of @p c as failed, for the error @p e of a phase or of
 * the output: with a text about the step where the sequence stopped, or
 * with mcp_slot_fail() for ENOMEM.
 */
static void
collatz_plugin_call_fail (struct collatz_plugin_call const *c,
                          int                               e)
{
	switch (e) {
	case EOVERFLOW:
		mcp_slot_tellf(c->out.slot, TOOL_FAILED,
		               "The number of step %" PRIu64 " is over %" PRIu64
		               " bits.", c->at.t, c->longest);
		break;
	case ENOTRECOVERABLE:
		mcp_slot_tellf(c->out.slot, TOOL_FAILED,
		               "The product of step %" PRIu64 " differs from "
		               "the groups.", c->at.t - 1);
		break;
	case EMSGSIZE:
		mcp_slot_tellf(c->out.slot, TOOL_FAILED,
		               "The rows are %" PRIu64 " columns wide, and a "
		               "row is at most %d columns. Pass first and "
		               "steps for a part of the sequence.", c->width,
		               COLLATZ_PLUGIN_WIDTH);
		break;
	case EFBIG:
		mcp_slot_tellf(c->out.slot, TOOL_FAILED,
		               c->tree ? "The output is over %u bytes at line %"
		                         PRIu64 ". Pass first and count for a "
		                         "part of the lines."
		                       : "The output is over %u bytes at step %"
		                         PRIu64 ". Pass first and steps for a "
		                         "part of the sequence.",
		               TOOL_OUTPUT_MAX, c->at.t);
		break;
	default:
		mcp_slot_fail(c->out.slot, e);
	}
}

/* Runs a slice of the call @p c: the phases of the call, a step of the
 * sequence at a time, until the output is complete, @p ns nanoseconds are
 * over, the output of the slice is half of the bytes that a step of the
 * loop can copy, or the pipe that the call writes into is full. Ends the
 * call with its output, or as failed. Returns true if the call continues:
 * the step() of the kind is queued then, or once the pipe has room.
 */
static bool
collatz_plugin_call_slice (struct collatz_plugin_call *c,
                           uint64_t                    ns)
{
	uint64_t const until = clk_monotonic_ns() + ns;
	bool full = false;
	int e = 0;

	do {
		switch (c->phase) {
		case COLLATZ_PLUGIN_PHASE_SEEK:
			e = collatz_plugin_call_seek(c);
			break;
		case COLLATZ_PLUGIN_PHASE_MEASURE:
			e = collatz_plugin_call_measure(c);
			break;
		case COLLATZ_PLUGIN_PHASE_PRINT:
			e = collatz_plugin_call_print(c);
			break;
		case COLLATZ_PLUGIN_PHASE_LEAVES:
			e = collatz_plugin_call_leaves(c);
			break;
		case COLLATZ_PLUGIN_PHASE_LEVELS:
			e = collatz_plugin_call_levels(c);
			break;
		case COLLATZ_PLUGIN_PHASE_SWEEP:
			e = collatz_plugin_call_sweep(c);
			break;
		case COLLATZ_PLUGIN_PHASE_NUMBERS:
			e = collatz_plugin_call_numbers(c);
			break;
		case COLLATZ_PLUGIN_PHASE_DONE:
			break;
		}
		/* A full pipe wakes the call once its reader has taken. */
		if (!e && !c->out.e && c->phase != COLLATZ_PLUGIN_PHASE_DONE)
			full = mcp_slot_wait_room(c->out.slot);
	} while (!e && !c->out.e && !full
	         && c->phase != COLLATZ_PLUGIN_PHASE_DONE
	         && clk_monotonic_ns() < until
	         && loop_room(c->loop, LOOP_COPY) >= LOOP_STEP_COPY / 2);

	(void)loop_work(c->loop, LOOP_TASKS, 1);
	plugin_out_flush(&c->out);
	if (!e)
		e = c->out.e;
	if (e) {
		collatz_plugin_call_fail(c, e);
		return false;
	}
	if (c->phase == COLLATZ_PLUGIN_PHASE_DONE) {
		mcp_slot_finish(c->out.slot, 0);
		return false;
	}
	return full || !mcp_slot_ready(c->out.slot);
}

/* The step() of the kind: runs the next slice of the call in @p slot. */
static void
collatz_plugin_step (struct mcp_slot *slot)
{
	void **const own = slot ? mcp_slot_own(slot) : nullptr;
	struct collatz_plugin_call *const c = own ? *own : nullptr;

	/* The step can run on an idle loop, with another slot and loop
	 * (TOOL_AWAY). */
	if (c) {
		c->out.slot = slot;
		c->loop = mcp_slot_loop(slot);
		(void)collatz_plugin_call_slice(c, COLLATZ_PLUGIN_SLICE);
	}
}

/* The drop() of the kind: frees the call in @p slot. */
static void
collatz_plugin_drop (struct mcp_slot *slot)
{
	void **const own = slot ? mcp_slot_own(slot) : nullptr;

	if (!own)
		return;

	struct collatz_plugin_call *c = *own;

	collatz_plugin_call_destroy(&c);
	*own = nullptr;
}

/* Returns the arguments that a call of the action @p action can contain.
 * The number of an action of a sequence is the arguments of a pseudorandom
 * number with @p random, and else n.
 */
static uint32_t
collatz_plugin_takes (size_t action,
                      bool   random)
{
	uint32_t const more = collatz_plugin_more[action];

	if (!(more & A(N)))
		return COLLATZ_PLUGIN_COMMON | more;
	return COLLATZ_PLUGIN_COMMON | COLLATZ_PLUGIN_SEQUENCE | (more & ~A(N))
	       | (random ? COLLATZ_PLUGIN_RANDOM : A(N));
}

/* The schema of each argument, as JSON. Each text is a string literal of
 * its own: the translation limits of C require a compiler to accept a
 * literal of 4095 bytes and no more, and -Wpedantic warns of a longer one.
 */
static char const *const collatz_plugin_schemas[COLLATZ_PLUGIN_ARGS] = {
	[COLLATZ_PLUGIN_ARG_ACTION] =
		"{\"type\":\"string\",\"enum\":["
		XL_JOIN(",", ",", COLLATZ_PLUGIN_ACTION_LIST(XL_JSON)) "],"
		"\"description\":\"sums: a name and a number on a line: steps, "
		"halvings, then the sums over the numbers of the steps: bits, "
		"ones, groups, lone (groups of one bit), free, touch, carry "
		"(gaps by event) and relay. table: a line for each step, with "
		"tabs: step, then bits, ones, groups, lone, free, touch, carry "
		"and relay of the number of the step, then the halvings of the "
		"step. groups: a line for each group of the number of each "
		"step, with tabs: step, position of the lowest bit, length, c "
		"if a carry enters the group, else -, gap above the group, "
		"event at the gap, or - at the top group. rows: the number of "
		"each step in binary, then the number after the last step. The "
		"highest 0 bit of a gap is t for a touch and c for a carry. "
		"images: for each step the row of the number, two rows with "
		"the images of the groups (groups 0, 2, 4 in the first row; "
		"groups 1, 3, 5 and the + 1 in the second), the product, and "
		"an empty line. Then the number after the last step. number: "
		"the number of each step on a line, from step first, steps of "
		"them and 1 by default, in the base base, such as 0x1b in the "
		"default base 16. profile: a name and "
		"a value on a line: low (the 0 bits removed from n), first, "
		"steps, stop (one if the number after the last step is 1, else "
		"steps), halvings, the sum of each count from bits to extra "
		"(see columns), start_bits, start_ones, start_groups (the "
		"number of step first), end_bits, end_ones, end_groups (the "
		"number after the last step), peak_bits and peak_step (the "
		"largest number of the output, and its step), descent (the "
		"first step whose number is less than the number of step "
		"first, or -), tame (the first steps whose halvings keep a cap "
		"c defined, after the rStation paper collatz_168: c is 1, a "
		"step of 1 halving makes c = min(1, 3c/2), a step of 2 needs c "
		"> 2/3 and makes c = (3c - 2)/4), protected (the first steps "
		"before a step of 3 or more halvings, or of 2 halvings after "
		"fewer than spacing steps of 1 since a step of 2). chains: a "
		"line for each kind and length of a "
		"chain in the numbers of the steps, with tabs: bottom or "
		"inner, c if a carry enters the chain, else -, length, count. "
		"A chain is groups of one bit in a row with a gap of one 0 bit "
		"between two, and its length is the number of the groups. A "
		"bottom chain starts at bit 0. sweep: a line for each record of "
		"stat over count odd numbers from n on, with a tab: the number "
		"and its value. A record is a value over that of every number "
		"before it. cylinders: a line for each leaf "
		"of the tree of word, with tabs: open or down, steps K, bits "
		"B, word, class, b, d, exceptions. class is B binary digits: "
		"the sequence of every odd number n whose lowest B bits are "
		"the class starts with the K steps of that word, where + after "
		"the last halvings is that many or more. For those n, 2^A "
		"T^K(n) = 3^K n + b, with T^K(n) the number after the K steps "
		"and A the halvings of those steps of n, which can be more "
		"than those of the word after a +. d = 2^A - 3^K with the "
		"halvings of the word. b and d are hexadecimal. down: d > 0, "
		"and T^K(n) < n for every such n but the exceptions "
		"(hexadecimal, = after a number with T^K(n) = n, - for none). "
		"open: d <= 0, and T^K(n) > n, but T^0(n) = n for the empty "
		"word. The leaves of "
		"an open word with depth left are the leaves of the words with "
		"one more step, and those of them with d > 0 are one leaf with "
		"+. levels: a line for each number of steps K after the steps "
		"of word, up to depth more, with tabs: K, the count of the "
		"open words of K steps in the tree of word, the share of their "
		"classes among the odd numbers as N/2^E, and the first 12 "
		"digits of the share. For a number n of those classes, T^k(n) "
		"> n for every k from one more than the steps of word to K.\"}",
	[COLLATZ_PLUGIN_ARG_N] =
		"{\"type\":[\"integer\",\"string\"],"
		"\"description\":\"The number, from 1: a JSON integer of at "
		"most 18446744073709551614, or a string of a number of up to "
		"16777216 bits without a sign: hexadecimal after 0x, binary "
		"after 0b, octal after 0, else decimal. Binary digits can be "
		"items with spaces between them: 1^5 is 5 copies of the digit, "
		"and (10)^5 is 5 copies of the digits in the parentheses, so "
		"0b1^3 0 (10)^2 is 0b11101010. The 0 bits at the low end of n "
		"are removed before step 0. sums adds the count of the removed "
		"bits to halvings if first is 0. For sweep: the first number of "
		"the range, or n + 1 if n is even.\"}",
	[COLLATZ_PLUGIN_ARG_BITS] =
		"{\"type\":\"integer\",\"minimum\":1,"
		"\"maximum\":16777216,"
		"\"description\":\"In place of n: the length in bits of a "
		"pseudorandom odd number. The same bits, seed and runs are the "
		"same number in every call.\"}",
	[COLLATZ_PLUGIN_ARG_SEED] =
		"{\"type\":\"integer\",\"minimum\":0,\"default\":0,"
		"\"description\":\"With bits: another seed is another "
		"number.\"}",
	[COLLATZ_PLUGIN_ARG_RUNS] =
		"{\"type\":\"boolean\",\"default\":false,"
		"\"description\":\"With bits: true makes a number of long runs "
		"of equal bits.\"}",
	[COLLATZ_PLUGIN_ARG_LOW] =
		"{\"type\":\"string\","
		"\"description\":\"Binary digits after 0b, in the notation of "
		"n, that are put below the number of n or of bits: that number "
		"is shifted left by the count of the digits, and the digits "
		"are added. The 0 digits at the high end of low count.\"}",
	[COLLATZ_PLUGIN_ARG_WORD] =
		"{\"type\":\"array\",\"items\":{\"type\":\"integer\","
		"\"minimum\":1,\"maximum\":4095},"
		"\"description\":\"For cylinders and levels: a word, the "
		"halvings of each of the first steps of a sequence, such as "
		"[1,1,2]. The default is the empty word.\"}",
	[COLLATZ_PLUGIN_ARG_REPEAT] =
		"{\"type\":\"integer\",\"minimum\":1,\"default\":1,"
		"\"description\":\"For cylinders and levels: the word is this "
		"many copies of word in a row.\"}",
	[COLLATZ_PLUGIN_ARG_DEPTH] =
		"{\"type\":\"integer\",\"minimum\":0,\"default\":0,"
		"\"description\":\"For cylinders and levels: the most steps "
		"of a word of the tree after the steps of word.\"}",
	[COLLATZ_PLUGIN_ARG_TRIPLE] =
		"{\"type\":\"boolean\",\"default\":false,"
		"\"description\":\"true: a step multiplies by 3 and adds "
		"nothing. The sequence never ends then, and the default of "
		"steps is 1.\"}",
	[COLLATZ_PLUGIN_ARG_FIRST] =
		"{\"type\":\"integer\",\"minimum\":0,\"default\":0,"
		"\"description\":\"The first step of the output. The steps "
		"before first are computed and not printed. If the sequence "
		"ends before first, the output starts at the number 1. For "
		"cylinders and levels: the first line of the output, at most "
		"1000000000 for cylinders. For sweep: the first record of the "
		"output.\"}",
	[COLLATZ_PLUGIN_ARG_STEPS] =
		"{\"type\":\"integer\",\"minimum\":1,"
		"\"description\":\"The most steps of the output. The default "
		"is every step to the end of the sequence, and 1 for "
		"number.\"}",
	[COLLATZ_PLUGIN_ARG_COUNT] =
		"{\"type\":\"integer\",\"minimum\":1,"
		"\"description\":\"For cylinders and levels: the most lines of "
		"the output, by default every line from first on. For sweep: "
		"the odd numbers of the range, at most 1000000000, by default "
		"1.\"}",
	[COLLATZ_PLUGIN_ARG_ABS] =
		"{\"type\":\"boolean\",\"default\":false,"
		"\"description\":\"For rows and images: false puts the lowest "
		"bit of every number in the last column, and true leaves every "
		"bit in the same column after the halvings of a step. For "
		"groups: true adds the halvings of all earlier steps to each "
		"position.\"}",
	[COLLATZ_PLUGIN_ARG_COLUMNS] =
		"{\"type\":\"array\",\"minItems\":1,"
		"\"maxItems\":16,\"items\":{\"type\":\"string\",\"enum\":["
		XL_JOIN(",", ",", COLLATZ_PLUGIN_COLUMN_LIST(XL_JSON)) "]},"
		"\"description\":\"For table: the columns of a line, in this "
		"order. The default is step, the counts from bits to relay, "
		"and halvings. lone0: groups of one bit that no carry enters. "
		"middle: groups of 3 or more bits, and groups of 2 bits that a "
		"carry enters. extra: the extra width of the top group. The "
		"next number is bits + extra - halvings bits long, with ones + "
		"lone0 - carry 1 bits in groups + middle + free - lone0 - "
		"carry groups, and 1 more group with triple.\"}",
	[COLLATZ_PLUGIN_ARG_SPACING] =
		"{\"type\":\"integer\",\"minimum\":1,\"maximum\":65536,"
		"\"default\":1,"
		"\"description\":\"For profile and sweep: the fewest steps of 1 "
		"halving between two steps of 2 halvings in the steps of "
		"protected.\"}",
	[COLLATZ_PLUGIN_ARG_STAT] =
		"{\"type\":\"string\",\"enum\":["
		XL_JOIN(",", ",", COLLATZ_PLUGIN_STAT_LIST(XL_JSON)) "],"
		"\"default\":\"steps\","
		"\"description\":\"For sweep: the value of a number. steps: the "
		"steps of its sequence. descent: the first step whose number is "
		"less than it, 0 for 1. peak: the largest number of its "
		"sequence, in decimal. tame and protected: as in profile, for "
		"its whole sequence.\"}",
	[COLLATZ_PLUGIN_ARG_BASE] =
		"{\"type\":\"integer\",\"minimum\":2,\"maximum\":36,"
		"\"default\":16,"
		"\"description\":\"For number: the base of the output, with "
		"the digits 0 to 9 and a to z, after 0b in the base 2, 0 in the "
		"base 8 and 0x in the base 16. The output in the base 2, 8, 10 "
		"or 16 is a number for n.\"}",
	[COLLATZ_PLUGIN_ARG_OFFSET] =
		"{\"type\":\"integer\",\"minimum\":0,"
		"\"description\":\"" TOOL_OFFSET_ABOUT "\"}",
};

/* Returns the definition of collatz as a new reference, or nullptr if
 * json-c cannot allocate memory. Its _meta.askai.takes lists the arguments
 * that a call of each action can contain, for the completion of clients
 * (collatz_plugin_takes()).
 */
static struct json_object *
collatz_plugin_definition (void const *service)
{
	(void)service;

	struct jb_form forms[2 * COLLATZ_PLUGIN_ACTIONS];
	size_t n = 0;

	/* An action of a sequence is in a set with n, and in a set with the
	 * arguments of a pseudorandom number. */
	for (size_t i = 0; i < COLLATZ_PLUGIN_ACTIONS; ++i)
		for (unsigned random = 0; random < 2; ++random) {
			if (random && !(collatz_plugin_more[i] & A(N)))
				break;
			forms[n++] = (struct jb_form){
				.args   = collatz_plugin_takes(i, random)
				          & ~A(ACTION),
				.action = i,
			};
		}

	struct json_object *takes =
		jb_takes(collatz_plugin_action_names, collatz_plugin_arg_names,
		         forms, n);
	struct json_object *def = json_tokener_parse(
		"{\"name\":\"collatz\",\"title\":\"Collatz sequences\","
		"\"description\":\"The groups of 1 bits in the numbers of a "
		"Collatz sequence. A step multiplies an odd number by 3, adds "
		"1, and removes the 0 bits at the low end of the product. The "
		"count of the removed bits is the halvings of the step. Steps "
		"are numbered from 0. The sequence ends at the number 1. A "
		"group is a maximal run of 1 bits. Multiplied by 3, a group of "
		"L bits becomes an image of L + x bits. The extra width x is 1 "
		"for a group of one bit that no carry enters, and 2 for every "
		"other group. The gap of g zero bits above a group is free if "
		"g > x, touch if g = x, and carry if g < x. At a carry gap, a "
		"carry enters the group above the gap. The + 1 is a carry that "
		"enters the lowest group. A relay is a group of one bit below "
		"a carry gap. Pass the number as n, or pass bits for a "
		"pseudorandom number. A call fails at a number that is over "
		"131072 bits and over twice as long as the number of the call. "
		"The output is the result alone. In a pipeline, the next call "
		"reads the numbers of number, table, groups, chains and sweep "
		"as numbers: number with steps gives the numbers of the "
		"sequence. The lines of the other actions are text.\","
		"\"annotations\":{\"readOnlyHint\":true,"
		"\"openWorldHint\":false}}");

	struct json_object *properties = json_object_new_object();

	for (size_t i = 0; i < COLLATZ_PLUGIN_ARGS; ++i)
		properties = jb_set_or_free(
			properties, collatz_plugin_arg_names[i].data,
			json_tokener_parse(collatz_plugin_schemas[i]));
	def = jb_set_or_free(def, "inputSchema", jb_set_or_free(
		json_tokener_parse("{\"type\":\"object\","
		                   "\"required\":[\"action\"],"
		                   "\"additionalProperties\":false}"),
		"properties", properties));

	struct json_object *meta =
		jb_set_or_free(json_object_new_object(), "takes", takes);

	return jb_set_or_free(def, "_meta",
	                      jb_set_or_free(json_object_new_object(), "askai",
	                                     meta));
}

/* Reads the argument columns of table into @p columns, whose
 * COLLATZ_PLUGIN_COLUMNS entries are COLLATZ_PLUGIN_COLUMN_NONE: @p val is
 * an array of 1 to COLLATZ_PLUGIN_COLUMNS names of
 * collatz_plugin_column_names. Returns 0, or EINVAL.
 */
static int
collatz_plugin_columns (struct json_object *val,
                        uint8_t            *columns)
{
	size_t const n = jb_len(val);

	if (!n || n > COLLATZ_PLUGIN_COLUMNS)
		return EINVAL;
	for (size_t i = 0; i < n; ++i) {
		size_t const column =
			cstr_view_index(collatz_plugin_column_names,
			                array_size(collatz_plugin_column_names),
			                jb_view(jb_at(val, i)));

		if (column == array_size(collatz_plugin_column_names))
			return EINVAL;
		columns[i] = (uint8_t)column;
	}
	return 0;
}

/* Starts a call of collatz in @p slot with the arguments @p args: checks
 * the arguments of the action, creates the call with its number or with
 * the tree of its word, and runs the first slice. The call parks if the
 * slice does not end it.
 */
static void
collatz_plugin_start (struct mcp_slot    *slot,
                      struct json_object *args)
{
	if (!slot)
		return;

	struct json_object *of[COLLATZ_PLUGIN_ARGS] = {};
	uint64_t seen = 0;
	struct cstr_view other = {};

	if (args && !json_object_is_type(args, json_type_object)) {
		mcp_slot_tell(slot,
		              CSTR_VIEW("The arguments must be a JSON object."),
		              TOOL_FAILED);
		return;
	}
	if (jb_args(args, collatz_plugin_arg_names, COLLATZ_PLUGIN_ARGS,
	            UINT64_MAX, of, &seen, &other)) {
		mcp_slot_tellf(slot, TOOL_FAILED,
		               "%.*s is not an argument of the tool.",
		               (int)other.len, other.data);
		return;
	}

	size_t const action =
		cstr_view_index(collatz_plugin_action_names,
		                COLLATZ_PLUGIN_ACTIONS,
		                jb_view(of[COLLATZ_PLUGIN_ARG_ACTION]));

	if (action == COLLATZ_PLUGIN_ACTIONS) {
		static struct cstr_view const actions = CSTR_VIEW_INIT(
			"The action argument must be one of: "
			XL_JOIN(", ", ", ", COLLATZ_PLUGIN_ACTION_LIST(XL_TEXT))
			".");

		mcp_slot_tell(slot, actions, TOOL_FAILED);
		return;
	}

	char const *const name = collatz_plugin_action_names[action].data;
	bool const sequence = collatz_plugin_more[action] & A(N);

	/* The number of a call is n, or the arguments of a pseudorandom
	 * number if the call contains bits. */
	bool const random = seen & A(BITS);
	uint64_t needs = A(ACTION);

	if (sequence && random && (seen & A(N))) {
		mcp_slot_tellf(slot, TOOL_FAILED,
		               "%s takes one number: n, or bits.", name);
		return;
	}
	if (sequence)
		needs |= random ? A(BITS) : A(N);

	uint64_t const takes = collatz_plugin_takes(action, random);
	uint64_t const wrong = (needs & ~seen) | (seen & ~takes);

	if (wrong) {
		unsigned const arg = stdc_trailing_zeros(wrong);

		mcp_slot_tellf(slot, TOOL_FAILED,
		               needs >> arg & 1 ? "%s needs the argument %s."
		                                : "%s takes no argument %s.",
		               name, collatz_plugin_arg_names[arg].data);
		return;
	}

	/* on is the arguments of COLLATZ_PLUGIN_TOGGLES that are true. */
	uint32_t on = 0;

	for (uint64_t left = seen & COLLATZ_PLUGIN_TOGGLES; left;
	     left &= left - 1) {
		unsigned const arg = stdc_trailing_zeros(left);

		if (!json_object_is_type(of[arg], json_type_boolean)) {
			mcp_slot_tellf(slot, TOOL_FAILED,
			               "The %s argument must be true or false.",
			               collatz_plugin_arg_names[arg].data);
			return;
		}
		if (json_object_get_boolean(of[arg]))
			on |= UINT32_C(1) << arg;
	}

	/* The output is at most most steps from the step first, or for
	 * cylinders at most most leaves from the leaf first. A sequence
	 * without + 1 never ends, so the default of steps is 1, as it is for
	 * number. */
	enum collatz_plugin_arg const count = sequence
	                                      ? COLLATZ_PLUGIN_ARG_STEPS
	                                      : COLLATZ_PLUGIN_ARG_COUNT;
	uint64_t first = 0;
	uint64_t most = on & A(TRIPLE) || action == COLLATZ_PLUGIN_NUMBER
	                ? 1 : UINT64_MAX;

	if (seen >> count & 1)
		most = jb_count(of[count], JB_UINT_MAX);
	if (!most
	    || ((seen & A(FIRST))
	        && jb_uint_checked(of[COLLATZ_PLUGIN_ARG_FIRST], JB_UINT_MAX,
	                           &first))) {
		mcp_slot_tellf(slot, TOOL_FAILED,
		               "first must be a whole number from 0, and %s a "
		               "whole number from 1, each at most "
		               "18446744073709551614.",
		               collatz_plugin_arg_names[count].data);
		return;
	}

	if (action == COLLATZ_PLUGIN_CYLINDERS
	    && first > COLLATZ_PLUGIN_PASSED) {
		mcp_slot_tell(slot, CSTR_VIEW(
			"first is at most 1000000000 for cylinders."),
		              TOOL_FAILED);
		return;
	}

	/* The step after the last step of the output, at most UINT64_MAX. */
	uint64_t const end = most > UINT64_MAX - first ? UINT64_MAX
	                                               : first + most;
	uint64_t const bits = jb_count(of[COLLATZ_PLUGIN_ARG_BITS],
	                               COLLATZ_PLUGIN_BITS);
	uint64_t seed = 0;

	if (random
	    && (!bits
	        || ((seen & A(SEED))
	            && jb_uint_checked(of[COLLATZ_PLUGIN_ARG_SEED], JB_UINT_MAX,
	                               &seed)))) {
		mcp_slot_tellf(slot, TOOL_FAILED, "bits must be a whole number "
		               "from 1 to %d, and seed a whole number from 0 "
		               "to 18446744073709551614.",
		               COLLATZ_PLUGIN_BITS);
		return;
	}

	uint64_t repeat = 1;
	uint64_t depth = 0;

	if (seen & A(REPEAT))
		repeat = jb_count(of[COLLATZ_PLUGIN_ARG_REPEAT],
		                  COLLATZ_WORD_STEPS);
	if (!repeat
	    || ((seen & A(DEPTH))
	        && jb_uint_checked(of[COLLATZ_PLUGIN_ARG_DEPTH],
	                           COLLATZ_WORD_STEPS, &depth))) {
		mcp_slot_tell(slot, CSTR_VIEW(
			"repeat must be a whole number from 1 to 2048, and "
			"depth a whole number from 0 to 2048."), TOOL_FAILED);
		return;
	}

	/* The columns of a line of table: those of the argument columns, or
	 * the step, the counts of the program collatz.c and the halvings. */
	uint8_t columns[COLLATZ_PLUGIN_COLUMNS];

	memset(columns, COLLATZ_PLUGIN_COLUMN_NONE, sizeof columns);
	if (!(seen & A(COLUMNS))) {
		columns[0] = COLLATZ_PLUGIN_COLUMN_STEP;
		for (unsigned i = 0; i < COLLATZ_PLUGIN_COUNTS; ++i)
			columns[1 + i] =
				(uint8_t)(COLLATZ_PLUGIN_COLUMN_TALLY + i);
		columns[1 + COLLATZ_PLUGIN_COUNTS] =
			COLLATZ_PLUGIN_COLUMN_HALVINGS;
	} else if (collatz_plugin_columns(of[COLLATZ_PLUGIN_ARG_COLUMNS],
	                                  columns)) {
		static struct cstr_view const names = CSTR_VIEW_INIT(
			"The columns argument must be an array of 1 to 16 of: "
			XL_JOIN(", ", ", ", COLLATZ_PLUGIN_COLUMN_LIST(XL_TEXT))
			".");

		mcp_slot_tell(slot, names, TOOL_FAILED);
		return;
	}

	uint64_t const spacing =
		seen & A(SPACING) ? jb_count(of[COLLATZ_PLUGIN_ARG_SPACING],
		                             COLLATZ_PLUGIN_SPACING)
		                  : 1;

	if (!spacing) {
		mcp_slot_tell(slot, CSTR_VIEW(
			"spacing must be a whole number from 1 to 65536."),
		              TOOL_FAILED);
		return;
	}

	uint64_t const base =
		seen & A(BASE) ? jb_count(of[COLLATZ_PLUGIN_ARG_BASE],
		                          COLLATZ_PLUGIN_BASE)
		               : 16;

	if (base < 2) {
		mcp_slot_tell(slot, CSTR_VIEW(
			"base must be a whole number from 2 to 36."),
		              TOOL_FAILED);
		return;
	}

	/* The numbers of a sweep are its argument count, and the lines of
	 * its output are not limited. */
	uint64_t const range =
		sequence && (seen & A(COUNT))
		? jb_count(of[COLLATZ_PLUGIN_ARG_COUNT], COLLATZ_PLUGIN_RANGE)
		: 1;

	if (!range) {
		mcp_slot_tell(slot, CSTR_VIEW(
			"count must be a whole number from 1 to 1000000000 for "
			"sweep."), TOOL_FAILED);
		return;
	}

	size_t const stat =
		seen & A(STAT)
		? cstr_view_index(collatz_plugin_stat_names,
		                  COLLATZ_PLUGIN_STATS,
		                  jb_view(of[COLLATZ_PLUGIN_ARG_STAT]))
		: COLLATZ_PLUGIN_STAT_STEPS;

	if (stat == COLLATZ_PLUGIN_STATS) {
		static struct cstr_view const stats = CSTR_VIEW_INIT(
			"The stat argument must be one of: "
			XL_JOIN(", ", ", ", COLLATZ_PLUGIN_STAT_LIST(XL_TEXT))
			".");

		mcp_slot_tell(slot, stats, TOOL_FAILED);
		return;
	}
	if (mcp_slot_offset(slot, args))
		return;

	void **const own = mcp_slot_own(slot);
	int e = EFAULT;
	struct collatz_plugin_call *c = !own ? nullptr :
		collatz_plugin_call_create(slot,
		                           (enum collatz_plugin_action)action,
		                           on, (uint32_t)base, first, end,
		                           columns, &e);

	if (!c) {
		mcp_slot_fail(slot, e);
		return;
	}

	/* The number of a sequence, or the tree of a word. */
	e = sequence
	    ? collatz_plugin_call_read(c, of[COLLATZ_PLUGIN_ARG_N], bits, seed,
	                               of[COLLATZ_PLUGIN_ARG_LOW])
	    : collatz_plugin_call_words(c, of[COLLATZ_PLUGIN_ARG_WORD],
	                                (uint32_t)repeat, (uint32_t)depth);
	if (!e && action == COLLATZ_PLUGIN_PROFILE)
		e = collatz_plugin_call_tape(c, (uint32_t)spacing);
	if (!e && action == COLLATZ_PLUGIN_SWEEP)
		e = collatz_plugin_call_range(c, (enum collatz_plugin_stat)stat,
		                              range, (uint32_t)spacing);
	if (e) {
		struct cstr_view text = {};

		switch (e) {
		case EINVAL:
			text = CSTR_VIEW(
				"The n argument must be a whole number from 1: "
				"a JSON integer of at most "
				"18446744073709551614, or a string of digits "
				"without a sign, hexadecimal after 0x, binary "
				"after 0b, octal after 0, else decimal. After "
				"0b, 1^5 is 5 copies of the digit and (10)^5 "
				"is 5 copies of the digits in the "
				"parentheses.");
			break;
		case ERANGE:
			text = CSTR_VIEW("The n argument must be a number of "
			                 "at most 16777216 bits.");
			break;
		case EILSEQ:
			text = CSTR_VIEW("The low argument must be a string "
			                 "of binary digits after 0b, in the "
			                 "notation of n.");
			break;
		case E2BIG:
			text = CSTR_VIEW("The number is over 16777216 bits "
			                 "with the bits of low below it.");
			break;
		case EDOM:
			text = CSTR_VIEW("The word argument must be an array "
			                 "of whole numbers from 1 to 4095: "
			                 "the halvings of each step.");
			break;
		case EOVERFLOW:
			text = CSTR_VIEW("The word is over 4095 halvings with "
			                 "repeat, or over 2048 steps with "
			                 "repeat and depth.");
			break;
		default:
			break;
		}
		collatz_plugin_call_destroy(&c);
		if (text.len)
			mcp_slot_tell(slot, text, TOOL_FAILED);
		else
			mcp_slot_fail(slot, e);
		return;
	}
	*own = c;
	if (collatz_plugin_call_slice(c, COLLATZ_PLUGIN_FIRST))
		mcp_slot_park(slot);
}

#undef A

struct plugin const askai_plugin = {
	.tools = {
		{
			.definition = collatz_plugin_definition,
			.start      = collatz_plugin_start,
			.step       = collatz_plugin_step,
			.drop       = collatz_plugin_drop,
			.flags      = TOOL_LENT | TOOL_PAGED | TOOL_DETACH
			              | TOOL_STREAM | TOOL_AWAY,
		},
	},
};
