#ifndef SLOTS_H
#define SLOTS_H

/* The slots of the process table that are not empty. This header is only for the
 * kernel: the servers include proc.h for the type of the table.
 */

#include <minix/bitmap.h>
#include "kernel/proc.h"

/* A bit for each slot of 'proc' that is not empty (proc_slot_use(),
 * proc_slot_free()). A loop over the processes reads only these slots: most
 * slots are empty, and a loop is part of each fork, exit and page table change.
 */
EXTERN bitchunk_t proc_slots[BITMAP_CHUNKS(NR_TASKS + NR_PROCS)];

#define proc_slot_use(p)	SET_BIT(proc_slots, (p) - proc)
#define proc_slot_free(p)	UNSET_BIT(proc_slots, (p) - proc)

/* Return the first slot from 'p' that is not empty, or END_PROC_ADDR. */
static inline struct proc *proc_slot_from(struct proc *p)
{
  unsigned int slot = p - proc;
  bitchunk_t bits;

  while (slot < NR_TASKS + NR_PROCS) {
	bits = MAP_CHUNK(proc_slots, slot) >> CHUNK_OFFSET(slot);
	if (bits != 0)
		return &proc[slot + __builtin_ctz(bits)];
	slot += BITCHUNK_BITS - CHUNK_OFFSET(slot);
  }
  return END_PROC_ADDR;
}

/* All slots from 'first' that are not empty. The loop can free slot 'p'. */
#define FOR_EACH_PROC_FROM(p, first) \
	for ((p) = proc_slot_from(first); (p) < END_PROC_ADDR; \
	    (p) = proc_slot_from((p) + 1))

#endif /* SLOTS_H */
