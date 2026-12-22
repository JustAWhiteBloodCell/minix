/* The pages of a region: a table from the number of a page in the region to its
 * phys_region.
 *
 * The table is a tree of nodes of SLOTS entries. The tree has only the nodes
 * that hold an entry, thus a large region with few pages costs little memory,
 * and a walk of its pages is fast. All nodes have one size, and come from the
 * slabs: the heap of VM can grow only in exclusive mode (docs/vm-threads.md).
 * The lock of the space of the region protects the table.
 */

#define _SYSTEM 1

#include <minix/config.h>
#include <minix/const.h>
#include <minix/type.h>

#include <assert.h>
#include <errno.h>
#include <string.h>

#include "proto.h"
#include "vm.h"
#include "sanitycheck.h"
#include "pageslots.h"

#define SHIFT	6
#define SLOTS	(1U << SHIFT)

struct slot_node {
	void	*sn_slot[SLOTS];	/* nodes, or the entries in a leaf */
};

/* The most levels: a tree of this height has a place for each number. */
#define LEVELS_MAX	((sizeof(vir_bytes) * 8 + SHIFT - 1) / SHIFT)

/* The index in a node whose leaves are 'level' levels below it. */
#define INDEX(slot, level)	(((slot) >> ((level) * SHIFT)) % SLOTS)

/* Tell if a tree of 'levels' levels has a place for 'slot'. */
static int has_place(int levels, vir_bytes slot)
{
	return levels == LEVELS_MAX ||
	    (levels > 0 && (slot >> (levels * SHIFT)) == 0);
}

static struct slot_node *node_new(struct page_slots *ps)
{
	struct slot_node *node;

	if (SLABALLOC(node)) {
		memset(node, 0, sizeof(*node));
		ps->ps_nodes++;
	}
	return node;
}

/*===========================================================================*
 *				slots_get				     *
 *===========================================================================*/
struct phys_region *slots_get(const struct page_slots *ps, vir_bytes slot)
{
	struct slot_node *node = ps->ps_root;
	int level;

	if (!has_place(ps->ps_levels, slot))
		return NULL;
	for (level = ps->ps_levels - 1; level > 0 && node != NULL; level--)
		node = node->sn_slot[INDEX(slot, level)];
	return node == NULL ? NULL : node->sn_slot[INDEX(slot, 0)];
}

/*===========================================================================*
 *				slots_set				     *
 *===========================================================================*/
int slots_set(struct page_slots *ps, vir_bytes slot,
	struct phys_region *pr)
{
/* Set the entry of 'slot'. It fails only if a new entry needs a node and there is
 * no memory. The nodes of removed entries stay until slots_free().
 */
	struct slot_node *node;
	void **p;
	int level;

	if (pr == NULL && !has_place(ps->ps_levels, slot))
		return OK;
	while (!has_place(ps->ps_levels, slot)) {
		if (ps->ps_root != NULL) {
			/* The tree gets a new root above the present one. */
			if ((node = node_new(ps)) == NULL)
				return ENOMEM;
			node->sn_slot[0] = ps->ps_root;
			ps->ps_root = node;
		}
		ps->ps_levels++;
	}

	p = (void **) &ps->ps_root;
	for (level = ps->ps_levels - 1; level >= 0; level--) {
		if ((node = *p) == NULL) {
			if (pr == NULL)
				return OK;
			if ((node = node_new(ps)) == NULL)
				return ENOMEM;
			*p = node;
		}
		p = &node->sn_slot[INDEX(slot, level)];
	}
	*p = pr;
	return OK;
}

/*===========================================================================*
 *				slots_max				     *
 *===========================================================================*/
vir_bytes slots_max(const struct page_slots *ps)
{
/* Return a limit for the number of entries of the table. */
	return (vir_bytes) ps->ps_nodes * SLOTS;
}

/*===========================================================================*
 *				slots_next				     *
 *===========================================================================*/
struct phys_region *slots_next(const struct page_slots *ps, vir_bytes *slot,
	vir_bytes end)
{
/* Return the first entry in ['*slot', 'end') and set '*slot' to its number, or
 * return NULL.
 */
	struct slot_node *node;
	vir_bytes step, i = *slot;
	int level;

	while (i < end && has_place(ps->ps_levels, i)) {
		node = ps->ps_root;
		for (level = ps->ps_levels - 1; level > 0 && node != NULL;
		    level--)
			node = node->sn_slot[INDEX(i, level)];
		if (node == NULL) {
			/* A node is missing: skip all slots below it. */
			step = (vir_bytes) 1 << ((level + 1) * SHIFT);
			if ((i | (step - 1)) >= end - 1)
				break;
			i = (i | (step - 1)) + 1;
			continue;
		}
		do {
			if (node->sn_slot[INDEX(i, 0)] != NULL) {
				*slot = i;
				return node->sn_slot[INDEX(i, 0)];
			}
			i++;
		} while (i < end && INDEX(i, 0) != 0);
	}
	return NULL;
}

/*===========================================================================*
 *				slots_free				     *
 *===========================================================================*/
static void free_node(struct slot_node *node, int level)
{
	unsigned int i;

	for (i = 0; i < SLOTS; i++) {
		if (node->sn_slot[i] == NULL)
			continue;
		assert(level > 0);	/* a leaf has no entries */
		free_node(node->sn_slot[i], level - 1);
	}
	SLABFREE(node);
}

void slots_free(struct page_slots *ps)
{
/* Free the nodes of a table that has no entries. */
	if (ps->ps_root != NULL)
		free_node(ps->ps_root, ps->ps_levels - 1);
	ps->ps_root = NULL;
	ps->ps_levels = 0;
	ps->ps_nodes = 0;
}
