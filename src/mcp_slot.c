/** @file mcp_slot.c
 *
 * The functions of a slot that need nothing but the slot, and the nested
 * calls of a call (mcp_slot.h). A nested call runs in a slot of its own,
 * which mcp_slot_nested_start() allocates beside a step that starts the
 * call, so that the call never starts inside a function of the call that
 * started it. The nested call ends as a call of a turn does
 * (mcp_slot_done() of src/mcp.c), whose last act for the role ROLE_NESTED
 * is mcp_slot_nested_end().
 */
#include <errno.h>
#include <stdlib.h>

#include <json-c/json.h>

#include "compat.h"
#include "mcp.h"
#include "mcp_slot.h"

/* The slot of a nested call. */
struct mcp_nested {
	struct mcp_slot  slot;    /* the call, in the role ROLE_NESTED */
	struct loop_step start;   /* the step that starts the call */
	struct mcp_slot *parent;  /* the call that started it */
};

void *
mcp_slot_instance (struct mcp_slot const *slot)
{
	return slot ? slot->inst : nullptr;
}

bool
mcp_slot_from_client (struct mcp_slot const *slot)
{
	return slot && slot->role == ROLE_OWN;
}

void **
mcp_slot_own (struct mcp_slot *slot)
{
	return slot ? &slot->own : nullptr;
}

struct cstr_view
mcp_slot_answer (struct mcp_slot const *slot)
{
	return cstr_view_dstr(&slot->answer);
}

void
mcp_slot_lend (struct mcp_slot  *slot,
               struct cstr_view  text)
{
	slot->lent = span((unsigned char *)(uintptr_t)text.data, text.len);
}

/* The step of a nested call that starts the call. */
static void
mcp_slot_nested_begin (struct loop      *loop,
                       struct loop_step *step)
{
	(void)loop;
	struct mcp_nested *const n = container_of(step, struct mcp_nested, start);
	/* Last, as the start may end the request, which frees n. */
	mcp_slot_start(&n->slot, n->slot.args);
}

int
mcp_slot_nested_start (struct mcp_slot    *slot,
                       uint32_t            tool,
                       struct json_object *args)
{
	int e = mcp_slot_live(slot, 0, 0);
	if (!e && slot->nested && !flag_how(slot->nested->flags))
		e = EBUSY;
	struct mcp_nested *n = slot && slot->nested
	                     ? container_of(slot->nested, struct mcp_nested, slot) : nullptr;
	if (!e && !n) {
		n = malloc(sizeof *n);
		if (!n) {
			e = ENOMEM;
		} else {
			*n = (struct mcp_nested){
				.slot = mcp_slot(slot->req, ROLE_NESTED),
				.start.fn = mcp_slot_nested_begin,
				.parent = slot,
			};
			slot->nested = &n->slot;
		}
	}
	if (e) {
		json_object_put(args);
		return e;
	}
	/* The nested call that ended before lets go of its call, its arguments
	 * and its output. The storage of its output stays for reuse. */
	json_object_put(n->slot.args);
	mcp_slot_reset(&n->slot);
	n->slot.tool = (uint8_t)tool;
	n->slot.args = args;
	loop_ready_bulk(mcp_slot_loop(slot), &n->start);
	return 0;
}

int
mcp_slot_nested_output (struct mcp_slot const *slot,
                        struct cstr_view      *output)
{
	if (!slot || !output)
		return EFAULT;
	*output = cstr_view(nullptr);
	struct mcp_slot const *const nested = slot->nested;
	if (!nested)
		return ENOENT;
	uint16_t const how = flag_how(nested->flags);
	if (!how)
		return EINPROGRESS;
	*output = cstr_view_span(mcp_slot_output(nested));
	return how == FLAG_COMPLETED ? 0 : EIO;
}

void
mcp_slot_nested_end (struct mcp_slot *slot)
{
	(void)mcp_slot_ready(container_of(slot, struct mcp_nested, slot)->parent);
}

void
mcp_slot_nested_free (struct mcp_slot *slot)
{
	struct mcp_slot *const nested = slot->nested;
	if (!nested)
		return;
	slot->nested = nullptr;
	struct mcp_nested *const n = container_of(nested, struct mcp_nested, slot);
	mcp_slot_release(nested);
	loop_unready(&n->start);
	json_object_put(nested->args);
	dstr_cleanup(&nested->answer);
	free(n);
}
