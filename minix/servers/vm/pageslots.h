#ifndef _PAGESLOTS_H
#define _PAGESLOTS_H 1

struct phys_region;
struct slot_node;

/* The pages of a region (pageslots.c). An empty table is all zeros. */
struct page_slots {
	struct slot_node *ps_root;
	int		ps_levels;
	int		ps_nodes;	/* nodes of the tree */
};

struct phys_region *slots_get(const struct page_slots *ps, vir_bytes slot);
int slots_set(struct page_slots *ps, vir_bytes slot,
	struct phys_region *pr);
vir_bytes slots_max(const struct page_slots *ps);
struct phys_region *slots_next(const struct page_slots *ps, vir_bytes *slot,
	vir_bytes end);
void slots_free(struct page_slots *ps);

#endif
