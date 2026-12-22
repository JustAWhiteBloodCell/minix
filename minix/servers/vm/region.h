
#ifndef _REGION_H
#define _REGION_H 1

#include <minix/callnr.h>
#include <minix/com.h>
#include <minix/config.h>
#include <minix/const.h>
#include <minix/ds.h>
#include <minix/endpoint.h>
#include <minix/minlib.h>
#include <minix/type.h>
#include <minix/ipc.h>
#include <minix/sysutil.h>
#include <minix/syslib.h>
#include <minix/const.h>

#include "phys_region.h"
#include "memtype.h"
#include "vm.h"
#include "fdref.h"

struct phys_block {
#if SANITYCHECKS
	u32_t			seencount;
#endif
	phys_bytes		phys;	/* physical memory */

	/* first in list of phys_regions that reference this block */
	struct phys_region	*firstregion;	
	/* The references: one for each mapping of the page, and one for the
	 * cache. A page of libc.so has a reference from each process.
	 */
	u32_t			refcount;
	u8_t			flags;
};

#define PBF_INCACHE		0x01
#define PBF_DIRTY		0x02	/* written through a shared file mapping */
#define PBF_DEVICE		0x04	/* device memory: VM does not free it */

typedef struct vir_region {
	vir_bytes	vaddr;	/* virtual address, offset from pagetable */
	vir_bytes	length;	/* length in bytes */
	struct phys_region	**physblocks;
	/* All pages of the region are in the slots [used_lo, used_end) of
	 * physblocks. A stack has 1024 slots and a few pages at its end.
	 */
	unsigned int	used_lo, used_end;
	u16_t		flags;
	struct vmproc *parent;	/* Process that owns this vir_region. */
	mem_type_t	*def_memtype; /* Default instantiated memory type. */
	int		remaps;
	int		id;     /* unique id */

	union {
		phys_bytes phys;	/* VR_DIRECT */
		struct {
			endpoint_t ep;
			vir_bytes vaddr;
			int id;
		} shared;
		struct phys_block *pb_cache;
		struct {
			int	inited;
			struct fdref	*fdref;
			u64_t	offset;
			u16_t	clearend;
		} file;
		struct {
			struct memobj	*obj;	/* see memobj.c */
			u64_t	offset;	/* offset of the region in obj */
			int	private; /* MAP_PRIVATE: copy at write */
			struct vir_region *next; /* next mapping of obj */
		} memobj;
	} param;

	/* AVL fields */
	struct vir_region *lower, *higher;
	int		factor;
} region_t;

/* Mapping flags: */
#define VR_WRITABLE	0x001	/* Process may write here. */
#define VR_NOACCESS	0x002	/* Process may not read or write here. */
#define VR_PHYS64K	0x004	/* Physical memory must be 64k aligned. */
#define VR_LOWER16MB	0x008
#define VR_LOWER1MB	0x010
#define VR_MAYWRITE	0x020	/* mprotect(2) may make the region writable */
#define VR_SHARED	0x040
#define VR_UNINITIALIZED 0x080	/* Do not clear after allocation  */

/* Mapping type: */
#define VR_ANON		0x100	/* Memory to be cleared and allocated */
#define VR_DIRECT	0x200	/* Mapped, but not managed by VM */
#define VR_PREALLOC_MAP	0x400   /* Preallocated map. */
#define VR_LOWER4GB	0x800	/* Physical memory below 4 GB. */
#define VR_WRITECOMB	0x1000	/* VR_DIRECT: write-combining */
#define VR_UNCACHED	0x2000	/* VR_DIRECT: uncached */

/* map_page_region_flags */
#define MF_PREALLOC    0x01

#endif

