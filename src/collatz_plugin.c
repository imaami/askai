/* collatz_plugin.c - a plugin with one tool, collatz, that prints the
 * groups of 1 bits in the numbers of a Collatz sequence and the events at
 * the gaps between the groups. src/collatz.h defines a group, the image of
 * a group, and the events free, touch and carry, and src/collatz.c reads
 * them from the limbs of a number.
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
 *   COLLATZ_TALLY_LIST() over the numbers of the steps, a name and a number
 *   on a line.
 * - table: a line for each step: the step, the counts of its number and
 *   the halvings, with a tab between two.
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
 * - number: the number of the step first, in hexadecimal.
 *
 * The output starts at the step first and ends after steps steps. The
 * steps before first are computed and not printed.
 *
 * The number of a call is the argument n, or a pseudorandom number of the
 * length bits (collatz_plugin_random()). n is a JSON integer, or a string
 * in the notation that strtoll() reads with the base 0, without a sign
 * (collatz_plugin_parse()). The 0 bits at the low end of n are removed
 * before step 0.
 *
 * The number of a call is at most COLLATZ_PLUGIN_BITS bits long, and a
 * number of a sequence at most COLLATZ_PLUGIN_LONGEST bits. A call fails
 * at the step whose number is longer, and at the step where the output
 * grows past TOOL_OUTPUT_MAX.
 *
 * A call computes its sequence in slices. start() runs a first slice of
 * COLLATZ_PLUGIN_FIRST nanoseconds, which is enough for the sequence of a
 * number of up to about 100 bits. If the output is not complete then, the
 * call parks, and each step() of the kind runs a slice of
 * COLLATZ_PLUGIN_SLICE nanoseconds. A slice ends between two steps of the
 * sequence, so it can be longer by the time of one step of the sequence.
 * That time is in the comment of collatz_plugin_call_print(). The memory
 * of a call is one struct collatz_plugin_call, and for rows and images
 * the two rows. The plugin defines no options and creates no instances.
 * check_collatz (tests/askai.py) runs it.
 */
#include <ctype.h>
#include <errno.h>
#include <gmp.h>
#include <inttypes.h>
#include <stdbit.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <json-c/json.h>

#include "clk.h"
#include "collatz.h"
#include "compat.h"
#include "jb.h"
#include "plugin.h"
#include "util.h"
#include "xlist.h"

PLUGIN_MANIFEST(.name = "collatz", .tools = { "collatz" });

static_assert(GMP_NUMB_BITS == 64, "the limbs of libgmp are 64 bits");

enum {
	/* bits of the number of a call, at most: of the argument n, and the
	 * largest value of the argument bits */
	COLLATZ_PLUGIN_BITS    = 1 << 16,
	/* bits of a number of a sequence, at most: the sequence of the number
	 * of COLLATZ_PLUGIN_BITS 1 bits grows to 2 * 3^65535 - 1 at step
	 * 65535, a number of 103872 bits */
	COLLATZ_PLUGIN_LONGEST = 2 * COLLATZ_PLUGIN_BITS,
	/* limbs of a number of a sequence, and of the product of one */
	COLLATZ_PLUGIN_LIMBS   = COLLATZ_PLUGIN_LONGEST / GMP_NUMB_BITS + 1,
	/* decimal digits of a number of COLLATZ_PLUGIN_BITS bits, at most */
	COLLATZ_PLUGIN_DIGITS  = 19729,
	/* the most decimal digits whose value is always less than 2^64 */
	COLLATZ_PLUGIN_CHUNK   = 19,
	/* bytes of a line of table or groups, at most */
	COLLATZ_PLUGIN_LINE    = 256,
	/* columns of a row, at most: the four rows of a step of images are
	 * less than half of the bytes that a step of the loop can copy */
	COLLATZ_PLUGIN_WIDTH   = LOOP_STEP_COPY / 8 - 2,
	/* nanoseconds of a slice in step(): TASK_SLICE_NS of src/task.h */
	COLLATZ_PLUGIN_SLICE   = 250000,
	/* nanoseconds of the slice in start(), which runs in the step of the
	 * loop that reads the request */
	COLLATZ_PLUGIN_FIRST   = 50000,
};
static_assert(COLLATZ_PLUGIN_BITS == 65536 && COLLATZ_PLUGIN_LONGEST == 131072,
              "the digits of 2^65536 - 1, and the texts of the tool");
static_assert((COLLATZ_TALLIES + 2) * (UTIL_DECIMAL + 1) <= COLLATZ_PLUGIN_LINE,
              "a line of table");

/* The arguments of the tool: X(ID, name). */
#define COLLATZ_PLUGIN_ARG_LIST(X) \
        X(ACTION, "action")        \
        X(N,      "n")             \
        X(BITS,   "bits")          \
        X(SEED,   "seed")          \
        X(RUNS,   "runs")          \
        X(TRIPLE, "triple")        \
        X(FIRST,  "first")         \
        X(STEPS,  "steps")         \
        X(ABS,    "abs")           \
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
	COLLATZ_PLUGIN_COMMON  = A(ACTION) | A(TRIPLE) | A(FIRST) | A(OFFSET),
	/* The arguments of a pseudorandom number, in place of n. */
	COLLATZ_PLUGIN_RANDOM  = A(BITS) | A(SEED) | A(RUNS),
	/* The arguments whose values are true or false. */
	COLLATZ_PLUGIN_TOGGLES = A(RUNS) | A(TRIPLE) | A(ABS),
};

/* The actions of the tool: X(ID, name, more). more is the arguments that
 * a call of the action can contain beside the number and
 * COLLATZ_PLUGIN_COMMON.
 */
#define COLLATZ_PLUGIN_ACTION_LIST(X)            \
        X(SUMS,   "sums",   A(STEPS))            \
        X(TABLE,  "table",  A(STEPS))            \
        X(GROUPS, "groups", A(STEPS) | A(ABS))   \
        X(ROWS,   "rows",   A(STEPS) | A(ABS))   \
        X(IMAGES, "images", A(STEPS) | A(ABS))   \
        X(NUMBER, "number", 0)

#define COLLATZ_PLUGIN_ACTION_ENUM(id, ...) COLLATZ_PLUGIN_##id,
enum collatz_plugin_action : uint16_t {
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

/* The names of the counts of a number. The name of an event is the name
 * of the count of the event.
 */
static struct cstr_view const collatz_plugin_names[COLLATZ_TALLIES] = {
	COLLATZ_TALLY_LIST(XL_VIEW)
};

/* The output of a call. The bytes of the output are appended to text, and
 * mcp_slot_write() copies text to the call when text is full and at the end
 * of each slice.
 */
struct collatz_plugin_out {
	struct mcp_slot *slot;     /* the slot of the call */
	uint64_t         written;  /* the bytes appended so far */
	int              e;        /* EFBIG from the append that made written
	                              more than TOOL_OUTPUT_MAX, or the first
	                              error of mcp_slot_write() */
	uint32_t         len;      /* the bytes in text */
	char             text[4096 - 24];
};

/* Copies the text of @p out to the call, and empties the text. */
static void
collatz_plugin_out_flush (struct collatz_plugin_out *out)
{
	size_t taken;

	if (!out->e && out->len)
		out->e = mcp_slot_write(out->slot,
		                        cstr_view_n(out->text, out->len), 0,
		                        &taken);
	out->len = 0;
}

/* Appends the @p len bytes at @p text to the output @p out. A text that
 * is longer than the storage of @p out is copied to the call at once. The
 * append that makes the output longer than TOOL_OUTPUT_MAX stores EFBIG in
 * out->e, and no byte is appended from then on.
 */
static void
collatz_plugin_out_put (struct collatz_plugin_out *out,
                        char const                *text,
                        size_t                     len)
{
	if (out->e)
		return;
	out->written += len;
	if (out->written > TOOL_OUTPUT_MAX) {
		out->e = EFBIG;
		return;
	}
	if (len > sizeof out->text - out->len)
		collatz_plugin_out_flush(out);
	if (len <= sizeof out->text) {
		memcpy(out->text + out->len, text, len);
		out->len += (uint32_t)len;
		return;
	}

	size_t taken;

	out->e = mcp_slot_write(out->slot, cstr_view_n(text, len), 0, &taken);
}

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

/* Appends a line of sums to the output @p out: @p name in a column of 10
 * bytes, and @p n.
 */
static void
collatz_plugin_out_sum (struct collatz_plugin_out *out,
                        struct cstr_view           name,
                        uint64_t                   n)
{
	enum { COLUMN = 10 };
	char line[COLUMN + UTIL_DECIMAL + 1];
	char *const end = line + sizeof line - 1;
	char *const at = end - util_decimal(end, n, 0).len - COLUMN;

	*end = '\n';
	memset(at, ' ', COLUMN);
	memcpy(at, name.data, name.len);
	collatz_plugin_out_put(out, at, (size_t)(end + 1 - at));
}

/* Returns the value of the digit @p c of a base up to 16, or 16 for a byte
 * that is no digit.
 */
static unsigned
collatz_plugin_digit (char c)
{
	if (c >= '0' && c <= '9')
		return (unsigned)(c - '0');

	char const letter = (char)(c | 0x20);

	return letter >= 'a' && letter <= 'f' ? (unsigned)(letter - 'a') + 10U
	                                      : 16U;
}

/* Reads the digits @p text of a number in the base 2, 8 or 16, without
 * zeros before them, into the limbs at @p n. Returns the number of limbs.
 * Stores 0 in @p *e, EINVAL for a byte that is no digit of the base, or
 * ERANGE for a number of more than COLLATZ_PLUGIN_BITS bits.
 */
static mp_size_t
collatz_plugin_parse_bits (struct cstr_view  text,
                           unsigned          base,
                           mp_limb_t        *n,
                           int              *e)
{
	/* The bits of a digit, and of the first digit without the zeros
	 * above its highest 1 bit. */
	unsigned const each = stdc_trailing_zeros(base);
	unsigned const top = collatz_plugin_digit(*text.data);
	mp_limb_t limb = 0;
	mp_size_t limbs = 0;
	unsigned fill = 0;

	*e = EINVAL;
	if (top >= base)
		return 0;
	*e = ERANGE;
	if ((text.len - 1) * each + stdc_bit_width(top) > COLLATZ_PLUGIN_BITS)
		return 0;
	*e = EINVAL;

	/* From the last digit, which is the lowest bits. limb is the bits
	 * of the next limb that are read, and fill is their number. */
	for (size_t i = text.len; i--; ) {
		mp_limb_t const digit = collatz_plugin_digit(text.data[i]);

		if (digit >= base)
			return 0;
		limb |= digit << fill;
		fill += each;
		if (fill < GMP_NUMB_BITS)
			continue;

		/* The bits of the digit that are over the limb are the
		 * lowest bits of the next limb. */
		n[limbs++] = limb;
		fill -= GMP_NUMB_BITS;
		limb = digit >> (each - fill);
	}
	if (limb)
		n[limbs++] = limb;
	*e = 0;
	return limbs;
}

/* Reads the decimal digits @p text of a number, without zeros before
 * them, into the limbs at @p n. Returns the number of limbs. Stores 0 in
 * @p *e, EINVAL for a byte that is no digit, or ERANGE for a number of
 * more than COLLATZ_PLUGIN_BITS bits. libgmp multiplies the limbs by a
 * power of 10 for each COLLATZ_PLUGIN_CHUNK digits, with its functions for
 * limbs, which allocate no memory.
 */
static mp_size_t
collatz_plugin_parse_decimal (struct cstr_view  text,
                              mp_limb_t        *n,
                              int              *e)
{
	mp_size_t limbs = 1;

	/* A number of COLLATZ_PLUGIN_DIGITS digits is less than 2^65540,
	 * which is not longer than the COLLATZ_PLUGIN_LIMBS limbs at n. */
	*e = ERANGE;
	if (text.len > COLLATZ_PLUGIN_DIGITS)
		return 0;
	*e = EINVAL;
	n[0] = 0;

	/* The first digits are those that are over a whole number of
	 * chunks, so that every later chunk is full. */
	for (size_t count = (text.len - 1) % COLLATZ_PLUGIN_CHUNK + 1; text.len;
	     count = COLLATZ_PLUGIN_CHUNK) {
		mp_limb_t value = 0;
		mp_limb_t scale = 1;

		for (size_t i = 0; i < count; ++i) {
			unsigned const digit =
				collatz_plugin_digit(text.data[i]);

			if (digit > 9)
				return 0;
			value = value * 10 + digit;
			scale *= 10;
		}
		text = cstr_view_slice(text, count, SIZE_MAX);

		/* The product and the sum are less than the scale times
		 * 2^(64 limbs), so the limb above the limbs is less than
		 * the scale. */
		mp_limb_t high = mpn_mul_1(n, n, limbs, scale);

		high += mpn_add_1(n, n, limbs, value);
		if (high)
			n[limbs++] = high;
	}
	*e = collatz_bits(n, limbs) > COLLATZ_PLUGIN_BITS ? ERANGE : 0;
	return limbs;
}

/* Reads the number @p text into the limbs at @p n: digits in the notation
 * that strtoll() reads with the base 0, without a sign. White space can
 * precede the number. The digits are hexadecimal after 0x, binary after
 * 0b, octal after 0, and else decimal. Returns the number of limbs.
 * Stores 0 in @p *e, EINVAL if @p text is not one such number from its
 * start to its end or the number is 0, or ERANGE for a number of more than
 * COLLATZ_PLUGIN_BITS bits.
 */
static mp_size_t
collatz_plugin_parse (struct cstr_view  text,
                      mp_limb_t        *n,
                      int              *e)
{
	unsigned base = 10;
	size_t prefix = 0;

	while (text.len && isspace((unsigned char)*text.data))
		text = cstr_view_slice(text, 1, SIZE_MAX);
	switch (text.len > 1 && *text.data == '0' ? text.data[1] | 0x20 : 0) {
	case 0:
		break;
	case 'x':
		base = 16;
		prefix = 2;
		break;
	case 'b':
		base = 2;
		prefix = 2;
		break;
	default:
		base = 8;
		prefix = 1;
	}
	text = cstr_view_slice(text, prefix, SIZE_MAX);
	while (text.len && *text.data == '0')
		text = cstr_view_slice(text, 1, SIZE_MAX);

	/* No digit is left of the number 0, and of a prefix alone. */
	*e = EINVAL;
	if (!text.len)
		return 0;
	return base == 10 ? collatz_plugin_parse_decimal(text, n, e)
	                  : collatz_plugin_parse_bits(text, base, n, e);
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
	uint64_t  t;      /* the step of the number: the multiplications
	                     before the number */
	uint64_t  shift;  /* in a call with abs, the halvings of those steps,
	                     and else 0 */
	mp_size_t limbs;  /* the limbs of the number */
};

/* What the next slice of a call does first. */
enum collatz_plugin_phase : uint16_t {
	COLLATZ_PLUGIN_SEEK,     /* multiplies the numbers of the steps before
	                            first, without output */
	COLLATZ_PLUGIN_MEASURE,  /* multiplies the numbers of the rows, for the
	                            width of the rows */
	COLLATZ_PLUGIN_PRINT,    /* appends the output of each step, and
	                            multiplies the number */
	COLLATZ_PLUGIN_DONE,     /* the output is complete */
};

/* A call, from start() to drop(). The pointer that mcp_slot_own() returns
 * for the call points to it.
 */
struct collatz_plugin_call {
	struct loop                *loop;
	/* Two rows of width + 1 bytes for rows and images, else nullptr. */
	char                       *rows;
	uint64_t                    first;    /* the first step of the output */
	uint64_t                    end;      /* the step after the last step
	                                         of the output */
	uint64_t                    width;    /* columns of the widest row */
	/* The halvings of the steps of the output, and the 0 bits at the low
	 * end of the argument n if first is 0. */
	uint64_t                    halvings;
	/* The sums of the counts of the numbers of the steps of the output. */
	uint64_t                    total[COLLATZ_TALLIES];
	struct collatz_step         s;        /* of n, in the phase print */
	struct collatz_plugin_at    at;       /* the place of n */
	struct collatz_plugin_at    from;     /* the place where the output
	                                         starts */
	mp_size_t                   product;  /* the limbs of m */
	/* The arguments of COLLATZ_PLUGIN_TOGGLES that are true, as bits of
	 * A(). */
	uint32_t                    on;
	enum collatz_plugin_action  action;
	enum collatz_plugin_phase   phase;
	struct collatz_plugin_out   out;
	/* The number of the sequence at the place at. */
	mp_limb_t                   n[COLLATZ_PLUGIN_LIMBS];
	/* The product of the last multiplication of n. */
	mp_limb_t                   m[COLLATZ_PLUGIN_LIMBS];
	/* For rows and images: a copy of the number at the place from. */
	mp_limb_t                   copy[COLLATZ_PLUGIN_LIMBS];
};

/* Returns a new call of the action @p action in @p slot. The output of
 * the call is the steps from @p first to the step before @p end, and
 * @p on is the arguments of COLLATZ_PLUGIN_TOGGLES that are true. The new
 * call contains no number: collatz_plugin_call_read() stores the number.
 * Returns nullptr and stores the error number in @p *e if memory runs out,
 * or if @p slot is nullptr.
 */
static struct collatz_plugin_call *
collatz_plugin_call_create (struct mcp_slot            *slot,
                            enum collatz_plugin_action  action,
                            uint32_t                    on,
                            uint64_t                    first,
                            uint64_t                    end,
                            int                        *e)
{
	struct loop *const loop = mcp_slot_loop(slot);
	struct collatz_plugin_call *const c =
		loop ? malloc(sizeof *c) : nullptr;

	*e = loop ? ENOMEM : EFAULT;
	if (!c)
		return nullptr;
	*c = (struct collatz_plugin_call){
		.loop   = loop,
		.first  = first,
		.end    = end,
		.on     = on,
		.action = action,
		.out    = { .slot = slot },
	};
	*e = 0;
	return c;
}

/* Frees the call @p *p_call and its rows, and sets @p *p_call to nullptr. */
static void
collatz_plugin_call_destroy (struct collatz_plugin_call **p_call)
{
	struct collatz_plugin_call *const c = *p_call;

	if (!c)
		return;
	free(c->rows);
	c->rows = nullptr;
	free(c);
	*p_call = nullptr;
}

/* Stores the number of the call @p c in c->n: the pseudorandom number of
 * @p bits bits for @p seed if @p bits is not 0, and else the argument
 * @p n, a JSON integer or a string of a number. The 0 bits at the low end
 * of the number are removed, and they are halvings of an output that
 * starts at step 0. Returns 0, EINVAL if @p n is no number from 1, or
 * ERANGE if @p n is longer than COLLATZ_PLUGIN_BITS bits.
 */
static int
collatz_plugin_call_read (struct collatz_plugin_call *c,
                          struct json_object         *n,
                          uint64_t                    bits,
                          uint64_t                    seed)
{
	uint64_t whole = 0;
	int e = 0;

	if (bits) {
		c->at.limbs = collatz_plugin_random(c->n, bits, seed,
		                                    c->on & A(RUNS));
	} else if (json_object_is_type(n, json_type_string)) {
		c->at.limbs = collatz_plugin_parse(jb_view(n), c->n, &e);
	} else {
		if (jb_uint_checked(n, UINT64_MAX, &whole) || !whole)
			e = EINVAL;
		c->n[0] = whole;
		c->at.limbs = 1;
	}
	if (e)
		return e;

	uint64_t const low = mpn_scan1(c->n, 0);

	c->at.limbs = collatz_shift(c->n, c->n, c->at.limbs, low);
	if (!c->first)
		c->halvings = low;
	return 0;
}

/* Returns true if the number of @p c is the last number before the step
 * @p last: the number of that step, or the number 1 of a sequence with
 * + 1, which ends there.
 */
static bool
collatz_plugin_call_ends (struct collatz_plugin_call const *c,
                          uint64_t                          last)
{
	return c->at.t == last
	       || (!(c->on & A(TRIPLE)) && c->at.limbs == 1 && c->n[0] == 1);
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
 * in c->m without the @p low 0 bits at its low end. Returns 0, or
 * EOVERFLOW if the number is over COLLATZ_PLUGIN_LONGEST bits. Such a
 * number is not longer than the limbs at c->n, and the call ends before
 * the number is multiplied.
 */
static int
collatz_plugin_call_advance (struct collatz_plugin_call *c,
                             uint64_t                    low)
{
	c->at.limbs = collatz_shift(c->n, c->m, c->product, low);
	++c->at.t;
	if (c->on & A(ABS))
		c->at.shift += low;
	return collatz_bits(c->n, c->at.limbs) > COLLATZ_PLUGIN_LONGEST
	       ? EOVERFLOW : 0;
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
 * @p out. The row is longer than @p len bytes: the newline is stored in
 * the row.
 */
static void
collatz_plugin_out_row (struct collatz_plugin_out *out,
                        char                      *row,
                        uint64_t                   len)
{
	row[len] = '\n';
	collatz_plugin_out_put(out, row, len + 1);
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
	collatz_plugin_out_row(&c->out, c->rows,
	                       collatz_plugin_call_columns(c));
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
		collatz_plugin_out_row(&c->out, row[r], len);
	}
	(void)collatz_plugin_call_binary(c, row[0], c->m, c->product);
	collatz_plugin_out_row(&c->out, row[0], columns);
	collatz_plugin_out_put(&c->out, "\n", 1);
}

/* Appends a line for each group of the number of @p c to the output of
 * @p c: the step, the position of the lowest bit, the length, c if a
 * carry enters the group and - if none does, the gap above the group, and
 * the event at that gap, or - at the top group.
 */
static void
collatz_plugin_call_groups (struct collatz_plugin_call *c)
{
	static struct cstr_view const none = CSTR_VIEW_INIT("-");
	char line[COLLATZ_PLUGIN_LINE];
	char *const end = line + sizeof line - 1;
	struct collatz_group g = collatz_group(c->n, c->at.limbs,
	                                       !(c->on & A(TRIPLE)));

	*end = '\n';
	do {
		struct cstr_view const event =
			g.gap ? collatz_plugin_names[g.event] : none;
		char *at = end - event.len;

		memcpy(at, event.data, event.len);
		at = collatz_plugin_field(at, g.gap);
		*--at = '\t';
		*--at = "-c"[g.carried];
		at = collatz_plugin_field(at, g.len);
		at = collatz_plugin_field(at, c->at.shift + g.pos);
		at = collatz_plugin_field(at, c->at.t);
		collatz_plugin_out_put(&c->out, at, (size_t)(end + 1 - at));
	} while (collatz_group_next(&g, c->n, c->at.limbs));
}

/* Appends the line of table of the step of @p c to the output of @p c:
 * the step, the counts of the number, and @p low, the halvings.
 */
static void
collatz_plugin_call_row (struct collatz_plugin_call *c,
                         uint64_t                    low)
{
	char line[COLLATZ_PLUGIN_LINE];
	char *const end = line + sizeof line - 1;
	char *at = end - util_decimal(end, low, 0).len;

	*end = '\n';
	for (unsigned i = COLLATZ_TALLIES; i--; )
		at = collatz_plugin_field(at, c->s.tally[i]);
	at = collatz_plugin_field(at, c->at.t);
	collatz_plugin_out_put(&c->out, at, (size_t)(end + 1 - at));
}

/* Appends the number of @p c in hexadecimal to the output of @p c, as
 * 0x1b.
 */
static void
collatz_plugin_call_hex (struct collatz_plugin_call *c)
{
	/* The zeros above the highest 1 bit of the highest limb are not
	 * printed. */
	size_t skip = stdc_leading_zeros(c->n[c->at.limbs - 1]) / 4U;

	collatz_plugin_out_put(&c->out, "0x", 2);
	for (mp_size_t i = c->at.limbs; i--; skip = 0) {
		char digits[GMP_NUMB_BITS / 4];
		mp_limb_t limb = c->n[i];

		for (size_t k = sizeof digits; k--; limb >>= 4U)
			digits[k] = "0123456789abcdef"[limb & 15U];
		collatz_plugin_out_put(&c->out, digits + skip,
		                       sizeof digits - skip);
	}
	collatz_plugin_out_put(&c->out, "\n", 1);
}

/* Appends the lines of sums of @p c to the output of @p c: the steps of
 * the output, the halvings, and the sum of each count.
 */
static void
collatz_plugin_call_sums (struct collatz_plugin_call *c)
{
	collatz_plugin_out_sum(&c->out, CSTR_VIEW("steps"),
	                       c->at.t - c->from.t);
	collatz_plugin_out_sum(&c->out, CSTR_VIEW("halvings"), c->halvings);
	for (unsigned i = 0; i < COLLATZ_TALLIES; ++i)
		collatz_plugin_out_sum(&c->out, collatz_plugin_names[i],
		                       c->total[i]);
}

/* The phase seek: multiplies the number of @p c once, or starts the output
 * at the number of the step first. If the sequence ends before that step,
 * the output starts at the number 1. The output of number is appended
 * here, and the other actions go on in the next phase. Returns 0, or
 * EOVERFLOW.
 */
static int
collatz_plugin_call_seek (struct collatz_plugin_call *c)
{
	if (!collatz_plugin_call_ends(c, c->first)) {
		uint64_t const low = collatz_plugin_call_multiply(c);

		return collatz_plugin_call_advance(c, low);
	}

	c->from = c->at;
	switch (c->action) {
	case COLLATZ_PLUGIN_NUMBER:
		collatz_plugin_call_hex(c);
		c->phase = COLLATZ_PLUGIN_DONE;
		break;
	case COLLATZ_PLUGIN_ROWS:
	case COLLATZ_PLUGIN_IMAGES:
		mpn_copyi(c->copy, c->n, c->at.limbs);
		c->phase = COLLATZ_PLUGIN_MEASURE;
		break;
	default:
		c->s = collatz_step(c->n, c->at.limbs, !(c->on & A(TRIPLE)));
		c->phase = COLLATZ_PLUGIN_PRINT;
	}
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
	c->phase = COLLATZ_PLUGIN_PRINT;
	return 0;
}

/* The phase print: appends the output of the step of @p c and multiplies
 * the number, or appends the end of the output at the last number. The
 * product is compared with the four properties that collatz_step()
 * computed from the groups of the number before it. Returns 0, EOVERFLOW,
 * ENOTRECOVERABLE if the product differs, or the error of the output of
 * the step, before the number is multiplied.
 *
 * One call is one step of the sequence, and no slice ends inside it. Its
 * time is the time of collatz_step() and of the output of the step. For a
 * number of 65536 random bits, the time of a step of sums or table is
 * 0.11 ms, of rows 0.26 ms, of groups 0.41 ms and of images 0.47 ms. For
 * a number of 131072 bits the times are twice as long, 0.9 ms at most
 * (Ryzen 9 5950X, clang 23 and gcc 16 with -O3).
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
			collatz_plugin_out_row(&c->out, c->rows,
			                       collatz_plugin_call_columns(c));
			break;
		default:
			break;
		}
		c->phase = COLLATZ_PLUGIN_DONE;
		return 0;
	}

	uint64_t const low = collatz_plugin_call_multiply(c);

	switch (c->action) {
	case COLLATZ_PLUGIN_TABLE:
		collatz_plugin_call_row(c, low);
		break;
	case COLLATZ_PLUGIN_GROUPS:
		collatz_plugin_call_groups(c);
		break;
	case COLLATZ_PLUGIN_ROWS:
		collatz_plugin_call_marked(c);
		break;
	case COLLATZ_PLUGIN_IMAGES:
		collatz_plugin_call_images(c);
		break;
	default:
		break;
	}
	if (c->out.e)
		return c->out.e;
	for (unsigned i = 0; i < COLLATZ_TALLIES; ++i)
		c->total[i] += c->s.tally[i];
	c->halvings += low;

	int const e = collatz_plugin_call_advance(c, low);

	if (e)
		return e;

	struct collatz_step const next = collatz_step(c->n, c->at.limbs,
	                                              !(c->on & A(TRIPLE)));

	if (!collatz_step_agrees(&c->s, &next, low))
		return ENOTRECOVERABLE;
	c->s = next;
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
		               "The number of step %" PRIu64 " is over %d "
		               "bits.", c->at.t, COLLATZ_PLUGIN_LONGEST);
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
		               "The output is over %u bytes at step %" PRIu64
		               ". Pass first and steps for a part of the "
		               "sequence.", TOOL_OUTPUT_MAX, c->at.t);
		break;
	default:
		mcp_slot_fail(c->out.slot, e);
	}
}

/* Runs a slice of the call @p c: the phases of the call, a step of the
 * sequence at a time, until the output is complete, @p ns nanoseconds are
 * over, or the output of the slice is half of the bytes that a step of the
 * loop can copy. Ends the call with its output, or as failed. Returns
 * true if the call continues: the step() of the kind is queued then.
 */
static bool
collatz_plugin_call_slice (struct collatz_plugin_call *c,
                           uint64_t                    ns)
{
	uint64_t const until = clk_monotonic_ns() + ns;
	int e = 0;

	do {
		switch (c->phase) {
		case COLLATZ_PLUGIN_SEEK:
			e = collatz_plugin_call_seek(c);
			break;
		case COLLATZ_PLUGIN_MEASURE:
			e = collatz_plugin_call_measure(c);
			break;
		case COLLATZ_PLUGIN_PRINT:
			e = collatz_plugin_call_print(c);
			break;
		case COLLATZ_PLUGIN_DONE:
			break;
		}
	} while (!e && !c->out.e && c->phase != COLLATZ_PLUGIN_DONE
	         && clk_monotonic_ns() < until
	         && loop_room(c->loop, LOOP_COPY) >= LOOP_STEP_COPY / 2);

	(void)loop_work(c->loop, LOOP_TASKS, 1);
	collatz_plugin_out_flush(&c->out);
	if (!e)
		e = c->out.e;
	if (e) {
		collatz_plugin_call_fail(c, e);
		return false;
	}
	if (c->phase == COLLATZ_PLUGIN_DONE) {
		mcp_slot_finish(c->out.slot, 0);
		return false;
	}
	return !mcp_slot_ready(c->out.slot);
}

/* The step() of the kind: runs the next slice of the call in @p slot. */
static void
collatz_plugin_step (struct mcp_slot *slot)
{
	void **const own = slot ? mcp_slot_own(slot) : nullptr;

	if (own && *own)
		(void)collatz_plugin_call_slice(*own, COLLATZ_PLUGIN_SLICE);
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

/* Returns the definition of collatz as a new reference, or nullptr if
 * json-c cannot allocate memory. Its _meta.askai.takes lists the arguments
 * that a call of each action can contain, for the completion of clients: a
 * set with n, and a set with the arguments of a pseudorandom number.
 */
static struct json_object *
collatz_plugin_definition (void const *service)
{
	(void)service;

	static uint32_t const numbers[] = { A(N), COLLATZ_PLUGIN_RANDOM };
	struct jb_form forms[array_size(numbers) * COLLATZ_PLUGIN_ACTIONS];
	size_t n = 0;

	for (size_t i = 0; i < COLLATZ_PLUGIN_ACTIONS; ++i)
		for (size_t k = 0; k < array_size(numbers); ++k)
			forms[n++] = (struct jb_form){
				.args   = (COLLATZ_PLUGIN_COMMON | numbers[k]
				           | collatz_plugin_more[i])
				          & ~A(ACTION),
				.action = i,
			};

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
		"pseudorandom number. A call fails at a number of more than "
		"131072 bits. The output is the result alone.\","
		"\"annotations\":{\"readOnlyHint\":true,"
		"\"openWorldHint\":false}}");

	/* The schema is a string literal of its own. The translation limits of
	 * C require a compiler to accept a literal of 4095 bytes and no more,
	 * and -Wpedantic warns of a longer one. */
	def = jb_set_or_free(def, "inputSchema", json_tokener_parse(
		"{\"type\":\"object\",\"properties\":{"
		"\"action\":{\"type\":\"string\",\"enum\":["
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
		"the number of step first, in hexadecimal.\"},"
		"\"n\":{\"type\":[\"integer\",\"string\"],"
		"\"description\":\"The number, from 1: a JSON integer, or a "
		"string of a number of up to 65536 bits without a sign: "
		"hexadecimal after 0x, binary after 0b, octal after 0, else "
		"decimal. The 0 bits at the low end of n are removed before "
		"step 0. sums adds the count of the removed bits to halvings "
		"if first is 0.\"},"
		"\"bits\":{\"type\":\"integer\",\"minimum\":1,"
		"\"maximum\":65536,"
		"\"description\":\"In place of n: the length in bits of a "
		"pseudorandom odd number. The same bits, seed and runs are the "
		"same number in every call.\"},"
		"\"seed\":{\"type\":\"integer\",\"minimum\":0,\"default\":0,"
		"\"description\":\"With bits: another seed is another "
		"number.\"},"
		"\"runs\":{\"type\":\"boolean\",\"default\":false,"
		"\"description\":\"With bits: true makes a number of long runs "
		"of equal bits.\"},"
		"\"triple\":{\"type\":\"boolean\",\"default\":false,"
		"\"description\":\"true: a step multiplies by 3 and adds "
		"nothing. The sequence never ends then, and the default of "
		"steps is 1.\"},"
		"\"first\":{\"type\":\"integer\",\"minimum\":0,\"default\":0,"
		"\"description\":\"The first step of the output. The steps "
		"before first are computed and not printed. If the sequence "
		"ends before first, the output starts at the number 1.\"},"
		"\"steps\":{\"type\":\"integer\",\"minimum\":1,"
		"\"description\":\"The most steps of the output. The default "
		"is every step to the end of the sequence.\"},"
		"\"abs\":{\"type\":\"boolean\",\"default\":false,"
		"\"description\":\"For rows and images: false puts the lowest "
		"bit of every number in the last column, and true leaves every "
		"bit in the same column after the halvings of a step. For "
		"groups: true adds the halvings of all earlier steps to each "
		"position.\"},"
		"\"offset\":{\"type\":\"integer\",\"minimum\":0,"
		"\"description\":\"" TOOL_OFFSET_ABOUT "\"}},"
		"\"required\":[\"action\"],\"additionalProperties\":false}"));

	struct json_object *meta =
		jb_set_or_free(json_object_new_object(), "takes", takes);

	return jb_set_or_free(def, "_meta",
	                      jb_set_or_free(json_object_new_object(), "askai",
	                                     meta));
}

/* Starts a call of collatz in @p slot with the arguments @p args: checks
 * the arguments of the action, creates the call with its number, and runs
 * the first slice. The call parks if the slice does not end it.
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

	if ((seen & A(N)) && (seen & A(BITS))) {
		mcp_slot_tellf(slot, TOOL_FAILED,
		               "%s takes one number: n, or bits.", name);
		return;
	}

	/* The number of a call is n, or the arguments of a pseudorandom
	 * number if the call contains bits. */
	bool const random = seen & A(BITS);
	uint64_t const needs = A(ACTION) | (random ? A(BITS) : A(N));
	uint64_t const takes = COLLATZ_PLUGIN_COMMON
	                       | collatz_plugin_more[action]
	                       | (random ? COLLATZ_PLUGIN_RANDOM : A(N));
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

	/* A sequence without + 1 never ends, so the default of steps is 1. */
	uint64_t first = 0;
	uint64_t steps = on & A(TRIPLE) ? 1 : UINT64_MAX;

	if (seen & A(STEPS))
		steps = jb_count(of[COLLATZ_PLUGIN_ARG_STEPS], UINT64_MAX);
	if (!steps
	    || ((seen & A(FIRST))
	        && jb_uint_checked(of[COLLATZ_PLUGIN_ARG_FIRST], UINT64_MAX,
	                           &first))) {
		mcp_slot_tell(slot, CSTR_VIEW(
			"first must be a whole number from 0, and steps a "
			"whole number from 1."), TOOL_FAILED);
		return;
	}

	/* The step after the last step of the output, at most UINT64_MAX. */
	uint64_t const end = steps > UINT64_MAX - first ? UINT64_MAX
	                                                : first + steps;
	uint64_t const bits = jb_count(of[COLLATZ_PLUGIN_ARG_BITS],
	                               COLLATZ_PLUGIN_BITS);
	uint64_t seed = 0;

	if (random
	    && (!bits
	        || ((seen & A(SEED))
	            && jb_uint_checked(of[COLLATZ_PLUGIN_ARG_SEED], UINT64_MAX,
	                               &seed)))) {
		mcp_slot_tellf(slot, TOOL_FAILED, "bits must be a whole number "
		               "from 1 to %d, and seed a whole number from 0.",
		               COLLATZ_PLUGIN_BITS);
		return;
	}
	if (mcp_slot_offset(slot, args))
		return;

	void **const own = mcp_slot_own(slot);
	int e = EFAULT;
	struct collatz_plugin_call *c = !own ? nullptr :
		collatz_plugin_call_create(slot,
		                           (enum collatz_plugin_action)action,
		                           on, first, end, &e);

	if (!c) {
		mcp_slot_fail(slot, e);
		return;
	}
	e = collatz_plugin_call_read(c, of[COLLATZ_PLUGIN_ARG_N], bits, seed);
	if (e) {
		collatz_plugin_call_destroy(&c);
		if (e == ERANGE)
			mcp_slot_tellf(slot, TOOL_FAILED,
			               "The n argument must be a number of at "
			               "most %d bits.", COLLATZ_PLUGIN_BITS);
		else
			mcp_slot_tell(slot, CSTR_VIEW(
				"The n argument must be a whole number from 1: "
				"a JSON integer, or a string of digits without "
				"a sign, hexadecimal after 0x, binary after "
				"0b, octal after 0, else decimal."),
			              TOOL_FAILED);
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
			              | TOOL_STREAM,
		},
	},
};
