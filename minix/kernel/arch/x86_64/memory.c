/*
 * Memory access of the kernel on x86_64.
 *
 * The kernel reaches all physical memory through the direct map
 * (X86_64_DIRECT_MAP_BASE). To copy from or to a process that does not own
 * the loaded page table, the kernel looks up each page in the page table of
 * the process, and copies through the direct map. The memory of the process
 * that owns the loaded page table, and of the kernel, is directly
 * accessible.
 */

#include "kernel/kernel.h"
#include "kernel/vm.h"

#include <machine/vm.h>

#include <minix/syslib.h>
#include <minix/cpufeature.h>
#include <string.h>
#include <assert.h>
#include <signal.h>
#include <stdlib.h>

#include "oxpcie.h"
#include "arch_proto.h"

#ifdef USE_APIC
#include "apic.h"
#ifdef USE_WATCHDOG
#include "kernel/watchdog.h"
#endif
#endif

#define HASPT(procptr) ((procptr)->p_seg.p_cr3 != 0)

/* The kernel does not use temporary mappings on x86_64. */
void mem_clear_mapcache(void)
{
}

/*
 * Get a kernel pointer to the memory at address 'addr' of process 'pr', or
 * to physical memory if pr is NULL. Reduce *bytes to the size that is
 * contiguous at the pointer. If 'write' is set, the memory must be
 * writable. Return 0 if the page is not mapped (or not writable): VM must
 * resolve the fault.
 */
static vir_bytes kernel_ptr(const struct proc *pr, vir_bytes addr,
	vir_bytes *bytes, int write)
{
	phys_bytes phys;
	u32_t pte;

	if (pr == NULL) {
		if (addr + *bytes < addr)
			return 0;
		return (vir_bytes) PHYS_TO_VIR(addr);
	}

	if (iskernelp(pr) || (pr == get_cpulocal_var(ptproc) &&
	    !RTS_ISSET(pr, RTS_VMINHIBIT))) {
		/* The memory is in the loaded page table. A page fault in
		 * the copy shows a page that VM must resolve. While VM changes
		 * the page table (VMINHIBIT), the TLB can have old entries:
		 * then read the page table in memory.
		 */
		return addr;
	}

	if (addr >= X86_64_USER_TOP)
		return 0;
	if (vm_lookup(pr, addr, &phys, &pte) != OK)
		return 0;
	if (write && !(pte & I386_VM_WRITE))
		return 0;
	*bytes = MIN(*bytes, I386_PAGE_SIZE - (addr % I386_PAGE_SIZE));
	return (vir_bytes) PHYS_TO_VIR(phys);
}

/*===========================================================================*
 *                           check_resumed_caller                            *
 *===========================================================================*/
static int check_resumed_caller(struct proc *caller)
{
	/* Returns the result from VM if caller was resumed, otherwise OK. */
	if (caller && (caller->p_misc_flags & MF_KCALL_RESUME)) {
		assert(caller->p_vmrequest.vmresult != VMSUSPEND);
		return caller->p_vmrequest.vmresult;
	}

	return OK;
}
  
/*===========================================================================*
 *				lin_lin_copy				     *
 *===========================================================================*/
static int lin_lin_copy(struct proc *srcproc, vir_bytes srclinaddr,
	struct proc *dstproc, vir_bytes dstlinaddr, vir_bytes bytes)
{
	phys_bytes addr;

	assert(get_cpulocal_var(ptproc));
	assert(get_cpulocal_var(proc_ptr));
	assert(read_cr3() == get_cpulocal_var(ptproc)->p_seg.p_cr3);

	if(srcproc) assert(!RTS_ISSET(srcproc, RTS_SLOT_FREE));
	if(dstproc) assert(!RTS_ISSET(dstproc, RTS_SLOT_FREE));
	assert(!RTS_ISSET(get_cpulocal_var(ptproc), RTS_SLOT_FREE));

	while(bytes > 0) {
		vir_bytes srcptr, dstptr;
		vir_bytes chunk = bytes;

		if (!(srcptr = kernel_ptr(srcproc, srclinaddr, &chunk, 0)))
			return EFAULT_SRC;
		if (!(dstptr = kernel_ptr(dstproc, dstlinaddr, &chunk, 1)))
			return EFAULT_DST;

		/* Check for overflow. */
		if (srcptr + chunk < srcptr) return EFAULT_SRC;
		if (dstptr + chunk < dstptr) return EFAULT_DST;

		/* Copy pages. */
		PHYS_COPY_CATCH(srcptr, dstptr, chunk, addr);

		if(addr) {
			/* If addr is nonzero, a page fault was caught. */
			if(addr >= srcptr && addr < (srcptr + chunk)) {
				return EFAULT_SRC;
			}
			if(addr >= dstptr && addr < (dstptr + chunk)) {
				return EFAULT_DST;
			}

			panic("lin_lin_copy fault out of range");

			/* Not reached. */
			return EFAULT;
		}

		/* Update counter and addresses for next iteration, if any. */
		bytes -= chunk;
		srclinaddr += chunk;
		dstlinaddr += chunk;
	}

	return OK;
}

/*===========================================================================*
 *                              umap_virtual                                 *
 *===========================================================================*/
phys_bytes umap_virtual(
  register struct proc *rp,		/* pointer to proc table entry for process */
  int seg,				/* T, D, or S segment */
  vir_bytes vir_addr,			/* virtual address in bytes within the seg */
  vir_bytes bytes			/* # of bytes to be copied */
)
{
	phys_bytes phys = 0;

	if(vm_lookup(rp, vir_addr, &phys, NULL) != OK) {
		printf("SYSTEM:umap_virtual: vm_lookup of %s: seg 0x%x: 0x%lx failed\n", rp->p_name, seg, vir_addr);
		phys = 0;
	} else {
		if(phys == 0)
			panic("vm_lookup returned phys: 0x%lx",  phys);
	}

	if(phys == 0) {
		printf("SYSTEM:umap_virtual: lookup failed\n");
		return 0;
	}

	/* Now make sure addresses are contiguous in physical memory
	 * so that the umap makes sense.
	 */
	if(bytes > 0 && vm_lookup_range(rp, vir_addr, NULL, bytes) != bytes) {
		printf("umap_virtual: %s: %lu at 0x%lx (vir 0x%lx) not contiguous\n",
			rp->p_name, bytes, vir_addr, vir_addr);
		return 0;
	}

	/* phys must be larger than 0 (or the caller will think the call
	 * failed), and address must not cross a page boundary.
	 */
	assert(phys);

	return phys;
}


/*===========================================================================*
 *                              vm_lookup                                    *
 *===========================================================================*/
int vm_lookup(const struct proc *proc, const vir_bytes virtual,
 phys_bytes *physical, u32_t *ptent)
{
	/* Walk the four levels of the page table of 'proc'. */
	static const int shift[X86_64_VM_LEVELS] = { X86_64_VM_PML4_SHIFT,
		X86_64_VM_PDPT_SHIFT, X86_64_VM_PD_SHIFT, X86_64_VM_PT_SHIFT };
	phys_bytes table;
	u64_t entry = 0;
	int level;

	assert(proc);
	assert(physical);
	assert(!isemptyp(proc));
	assert(HASPT(proc));

	table = proc->p_seg.p_cr3 & X86_64_VM_ADDR_MASK;
	for (level = 0; level < X86_64_VM_LEVELS; level++) {
		u64_t *t = PHYS_TO_VIR(table);

		entry = t[X86_64_VM_INDEX(virtual, shift[level])];
		if (!(entry & I386_VM_PRESENT))
			return EFAULT;

		/* A large page in the PDPT (1 GB) or the PD (2 MB). */
		if (level > 0 && level < X86_64_VM_LEVELS - 1 &&
		    (entry & I386_VM_PS)) {
			phys_bytes size = (phys_bytes) 1 << shift[level];
			*physical = (entry & X86_64_VM_ADDR_MASK & ~(size - 1)) +
				(virtual & (size - 1));
			if (ptent) *ptent = (u32_t) entry;
			return OK;
		}
		table = entry & X86_64_VM_ADDR_MASK;
	}

	if (ptent) *ptent = (u32_t) entry;
	*physical = table + (virtual % I386_PAGE_SIZE);
	return OK;
}

/*===========================================================================*
 *				vm_lookup_range				     *
 *===========================================================================*/
size_t vm_lookup_range(const struct proc *proc, vir_bytes vir_addr,
	phys_bytes *phys_addr, size_t bytes)
{
	/* Look up the physical address corresponding to linear virtual address
	 * 'vir_addr' for process 'proc'. Return the size of the range covered
	 * by contiguous physical memory starting from that address; this may
	 * be anywhere between 0 and 'bytes' inclusive. If the return value is
	 * nonzero, and 'phys_addr' is non-NULL, 'phys_addr' will be set to the
	 * base physical address of the range. 'vir_addr' and 'bytes' need not
	 * be page-aligned, but the caller must have verified that the given
	 * linear range is valid for the given process at all.
	 */
	phys_bytes phys, next_phys;
	size_t len;

	assert(proc);
	assert(bytes > 0);
	assert(HASPT(proc));

	/* Look up the first page. */
	if (vm_lookup(proc, vir_addr, &phys, NULL) != OK)
		return 0;

	if (phys_addr != NULL)
		*phys_addr = phys;

	len = I386_PAGE_SIZE - (vir_addr % I386_PAGE_SIZE);
	vir_addr += len;
	next_phys = phys + len;

	/* Look up any next pages and test physical contiguity. */
	while (len < bytes) {
		if (vm_lookup(proc, vir_addr, &phys, NULL) != OK)
			break;

		if (next_phys != phys)
			break;

		len += I386_PAGE_SIZE;
		vir_addr += I386_PAGE_SIZE;
		next_phys += I386_PAGE_SIZE;
	}

	/* We might now have overshot the requested length somewhat. */
	return MIN(bytes, len);
}

/*===========================================================================*
 *				vm_check_range				     *
 *===========================================================================*/
int vm_check_range(struct proc *caller, struct proc *target,
	vir_bytes vir_addr, size_t bytes, int writeflag)
{
	/* Public interface to vm_suspend(), for use by kernel calls. On behalf
	 * of 'caller', call into VM to check linear virtual address range of
	 * process 'target', starting at 'vir_addr', for 'bytes' bytes. This
	 * function assumes that it will called twice if VM returned an error
	 * the first time (since nothing has changed in that case), and will
	 * then return the error code resulting from the first call. Upon the
	 * first call, a non-success error code is returned as well.
	 */
	int r;

	if ((caller->p_misc_flags & MF_KCALL_RESUME) &&
			(r = caller->p_vmrequest.vmresult) != OK)
		return r;

	vm_suspend(caller, target, vir_addr, bytes, VMSTYPE_KERNELCALL,
		writeflag);

	return VMSUSPEND;
}

/*===========================================================================*
 *                                 vmmemset                                  *
 *===========================================================================*/
int vm_memset(struct proc* caller, endpoint_t who, phys_bytes ph, int c,
	phys_bytes count)
{
	u32_t pattern;
	struct proc *whoptr = NULL;
	phys_bytes cur_ph = ph;
	phys_bytes left = count;
	vir_bytes ptr, chunk, pfa;
	int r;

	if ((r = check_resumed_caller(caller)) != OK)
		return r;

	/* NONE for physical, otherwise virtual */
	if (who != NONE && !(whoptr = endpoint_lookup(who)))
		return ESRCH;

	c &= 0xFF;
	pattern = c | (c << 8) | (c << 16) | (c << 24);

	assert(!get_cpulocal_var(catch_pagefaults));
	get_cpulocal_var(catch_pagefaults) = 1;

	while (left > 0) {
		chunk = left;
		ptr = kernel_ptr(whoptr, cur_ph, &chunk, 1);

		/* If a page fault happens, pfa is non-null */
		if (!ptr || (pfa = phys_memset(ptr, pattern, chunk))) {

			/* If a process pagefaults, VM may help out */
			if (whoptr) {
				vm_suspend(caller, whoptr, ph, count,
						   VMSTYPE_KERNELCALL, 1);
				assert(get_cpulocal_var(catch_pagefaults));
				get_cpulocal_var(catch_pagefaults) = 0;
				return VMSUSPEND;
			}

			/* Pagefault when phys copying ?! */
			panic("vm_memset: pf addr=%lx len=%lu\n", ptr, chunk);
		}

		cur_ph += chunk;
		left -= chunk;
	}

	assert(get_cpulocal_var(catch_pagefaults));
	get_cpulocal_var(catch_pagefaults) = 0;

	return OK;
}

/*===========================================================================*
 *				virtual_copy_f				     *
 *===========================================================================*/
int virtual_copy_f(
  struct proc * caller,
  struct vir_addr *src_addr,	/* source virtual address */
  struct vir_addr *dst_addr,	/* destination virtual address */
  vir_bytes bytes,		/* # of bytes to copy  */
  int vmcheck			/* if nonzero, can return VMSUSPEND */
)
{
/* Copy bytes from virtual address src_addr to virtual address dst_addr. */
  struct vir_addr *vir_addr[2];	/* virtual source and destination address */
  int i, r;
  struct proc *procs[2];

  assert((vmcheck && caller) || (!vmcheck && !caller));

  /* Check copy count. */
  if (bytes <= 0) return(EDOM);

  /* Do some more checks and map virtual addresses to physical addresses. */
  vir_addr[_SRC_] = src_addr;
  vir_addr[_DST_] = dst_addr;

  for (i=_SRC_; i<=_DST_; i++) {
  	endpoint_t proc_e = vir_addr[i]->proc_nr_e;
	int proc_nr;
	struct proc *p;

	if(proc_e == NONE) {
		p = NULL;
	} else {
		if(!isokendpt(proc_e, &proc_nr)) {
			copy_warn("virtual_copy: no reasonable endpoint\n");
			return ESRCH;
		}
		p = proc_addr(proc_nr);
	}

	procs[i] = p;
  }

  if ((r = check_resumed_caller(caller)) != OK)
	return r;

  if((r=lin_lin_copy(procs[_SRC_], vir_addr[_SRC_]->offset,
  	procs[_DST_], vir_addr[_DST_]->offset, bytes)) != OK) {
	int writeflag;
  	struct proc *target = NULL;
  	phys_bytes lin;
  	if(r != EFAULT_SRC && r != EFAULT_DST)
  		panic("lin_lin_copy failed: %d",  r);
  	if(!vmcheck || !caller) {
    		return r;
  	}

  	if(r == EFAULT_SRC) {
  		lin = vir_addr[_SRC_]->offset;
  		target = procs[_SRC_];
		writeflag = 0;
  	} else if(r == EFAULT_DST) {
  		lin = vir_addr[_DST_]->offset;
  		target = procs[_DST_];
		writeflag = 1;
  	} else {
  		panic("r strange: %d",  r);
  	}

	assert(caller);
	assert(target);

	/* Only exclusive mode can change the state of the caller and of VM:
	 * the kernel does the call again (kernel_call_shared()).
	 */
	if (bkl_is_shared())
		return VMSUSPEND;

	vm_suspend(caller, target, lin, bytes, VMSTYPE_KERNELCALL, writeflag);
	return VMSUSPEND;
  }

  return OK;
}

/*===========================================================================*
 *				data_copy				     *
 *===========================================================================*/
int data_copy(const endpoint_t from_proc, const vir_bytes from_addr,
	const endpoint_t to_proc, const vir_bytes to_addr,
	size_t bytes)
{
  struct vir_addr src, dst;

  src.offset = from_addr;
  dst.offset = to_addr;
  src.proc_nr_e = from_proc;
  dst.proc_nr_e = to_proc;
  assert(src.proc_nr_e != NONE);
  assert(dst.proc_nr_e != NONE);

  return virtual_copy(&src, &dst, bytes);
}

/*===========================================================================*
 *				data_copy_vmcheck			     *
 *===========================================================================*/
int data_copy_vmcheck(struct proc * caller,
	const endpoint_t from_proc, const vir_bytes from_addr,
	const endpoint_t to_proc, const vir_bytes to_addr,
	size_t bytes)
{
  struct vir_addr src, dst;

  src.offset = from_addr;
  dst.offset = to_addr;
  src.proc_nr_e = from_proc;
  dst.proc_nr_e = to_proc;
  assert(src.proc_nr_e != NONE);
  assert(dst.proc_nr_e != NONE);

  return virtual_copy_vmcheck(caller, &src, &dst, bytes);
}

/* The kernel needs no memory of VM for copies on x86_64. */
void memory_init(void)
{
}

/*===========================================================================*
 *				arch_proc_init				     *
 *===========================================================================*/
void arch_proc_init(struct proc *pr, const vir_bytes ip, const vir_bytes sp,
	const vir_bytes ps_str, char *name)
{
	arch_proc_reset(pr);
	strlcpy(pr->p_name, name, sizeof(pr->p_name));

	/* set custom state we know */
	pr->p_reg.pc = ip;
	pr->p_reg.sp = sp;
	/* crt0 reads ps_strings from %rbx. The start function of a new
	 * thread reads its argument from %rdi: PM gives it as ps_str.
	 */
	pr->p_reg.bx = ps_str;
	pr->p_reg.di = ps_str;

	/* The I/O privilege level belongs to the process: a new thread of a
	 * service gets the level of its process (see do_iopenable()).
	 */
	if (priv(pr) != NULL && priv_leader(pr) != pr &&
	    priv(priv_leader(pr))->s_iopl)
		enable_iop(pr);
}

/*
 * The kernel uses its direct map for the local APIC and the I/O APICs
 * (APIC_KADDR()), so VM maps only the pages for user processes and the
 * OXPCIe serial card.
 */
static int oxpcie_mapping_index = -1,
	usermapped_glo_index = -1,
	usermapped_index = -1, first_um_idx = -1;

extern char usermapped_start, usermapped_end, usermapped_nonglo_start;

int arch_phys_map(const int index,
			phys_bytes *addr,
			phys_bytes *len,
			int *flags)
{
	static int first = 1;
	int freeidx = 0;
	static char *ser_var = NULL;
	vir_bytes glo_len = (vir_bytes) &usermapped_nonglo_start -
			(vir_bytes) &usermapped_start;

	if(first) {
		memset(&minix_kerninfo, 0, sizeof(minix_kerninfo));
		if(glo_len > 0) {
			usermapped_glo_index = freeidx++;
		}
		
		usermapped_index = freeidx++;
		first_um_idx = usermapped_index;
		if(usermapped_glo_index != -1)
			first_um_idx = usermapped_glo_index;

#ifdef CONFIG_OXPCIE
		if((ser_var = env_get("oxpcie"))) {
			if(ser_var[0] != '0' || ser_var[1] != 'x') {
				printf("oxpcie address in hex please\n");
			} else {
				printf("oxpcie address is %s\n", ser_var);
				oxpcie_mapping_index = freeidx++;
			}
		}
#endif

		first = 0;
	}

	if(index == usermapped_glo_index) {
		*addr = vir2phys(&usermapped_start);
		*len = glo_len;
		*flags = VMMF_USER | VMMF_GLO;
		return OK;
	}
	else if(index == usermapped_index) {
		*addr = vir2phys(&usermapped_nonglo_start);
		*len = (vir_bytes) &usermapped_end -
			(vir_bytes) &usermapped_nonglo_start;
		*flags = VMMF_USER;
		return OK;
	}

#if CONFIG_OXPCIE
	if(index == oxpcie_mapping_index) {
		*addr = strtoul(ser_var+2, NULL, 16);
		*len = 0x4000;
		*flags = VMMF_UNCACHED | VMMF_WRITE;
		return OK;
	}
#endif

	return EINVAL;
}

int arch_phys_map_reply(const int index, const vir_bytes addr)
{
#if CONFIG_OXPCIE
	if (index == oxpcie_mapping_index) {
		oxpcie_set_vaddr((unsigned char *) addr);
		return OK;
	}
#endif
	if(index == first_um_idx) {
		extern struct minix_ipcvecs minix_ipcvecs_syscall,
			minix_ipcvecs_softint;
		extern vir_bytes usermapped_offset;
		assert(addr < (vir_bytes) &usermapped_start);
		usermapped_offset = addr - (vir_bytes) &usermapped_start;
#define FIXEDPTR(ptr) (void *) ((vir_bytes)ptr + usermapped_offset)
#define FIXPTR(ptr) ptr = FIXEDPTR(ptr)
#define ASSIGN(minixstruct) minix_kerninfo.minixstruct = FIXEDPTR(&minixstruct)
		ASSIGN(kinfo);
		ASSIGN(machine);
		ASSIGN(kmessages);
		ASSIGN(loadinfo);
		ASSIGN(kuserinfo);
		ASSIGN(arm_frclock); /* eh, why not. */
		ASSIGN(kclockinfo);
		minix_kerninfo.timepage = FIXEDPTR(&ktimepage);
		minix_kerninfo.ki_flags |= MINIX_KIF_TIMEPAGE;
		kuserinfo.kui_lwpctl = FIXEDPTR(klwpctl);

		/* The IPC routines to map into processes. All x86_64
		 * processors have SYSCALL.
		 */
		minix_kerninfo.minix_ipcvecs = &minix_ipcvecs_syscall;

		/* adjust the pointers of the functions and the struct
		 * itself to the user-accessible mapping
		 */
		FIXPTR(minix_kerninfo.minix_ipcvecs->send);
		FIXPTR(minix_kerninfo.minix_ipcvecs->receive);
		FIXPTR(minix_kerninfo.minix_ipcvecs->sendrec);
		FIXPTR(minix_kerninfo.minix_ipcvecs->senda);
		FIXPTR(minix_kerninfo.minix_ipcvecs->sendnb);
		FIXPTR(minix_kerninfo.minix_ipcvecs->replyrec);
		FIXPTR(minix_kerninfo.minix_ipcvecs->notify);
		FIXPTR(minix_kerninfo.minix_ipcvecs->do_kernel_call);
		FIXPTR(minix_kerninfo.minix_ipcvecs->park);
		FIXPTR(minix_kerninfo.minix_ipcvecs->unpark);
		FIXPTR(minix_kerninfo.minix_ipcvecs->pool_receive);
		FIXPTR(minix_kerninfo.minix_ipcvecs->pool_sendnb);
		FIXPTR(minix_kerninfo.minix_ipcvecs->pool_replyrec);
		FIXPTR(minix_kerninfo.minix_ipcvecs->faultrec);
		FIXPTR(minix_kerninfo.minix_ipcvecs->waitaddr);
		FIXPTR(minix_kerninfo.minix_ipcvecs->wakeaddr);
		FIXPTR(minix_kerninfo.minix_ipcvecs->addrkey);
		FIXPTR(minix_kerninfo.minix_ipcvecs);

		minix_kerninfo.kerninfo_magic = KERNINFO_MAGIC;
		minix_kerninfo.minix_feature_flags = minix_feature_flags;
		minix_kerninfo_user = (vir_bytes) FIXEDPTR(&minix_kerninfo);

		/* if libc_ipc is set, disable usermapped ipc functions
		 * and force binaries to use in-libc fallbacks.
		 */
		if(env_get("libc_ipc")) {
			printf("kernel: forcing in-libc fallback ipc style\n");
			minix_kerninfo.minix_ipcvecs = NULL;
		} else {
			minix_kerninfo.ki_flags |= MINIX_KIF_IPCVECS;
		}

		minix_kerninfo.ki_flags |= MINIX_KIF_USERINFO;

		return OK;
	}

	if(index == usermapped_index) return OK;

	return EINVAL;
}

int arch_enable_paging(struct proc * caller)
{
	assert(caller->p_seg.p_cr3);

	/* load caller's page table */
	switch_address_space(caller);

#ifdef CONFIG_SMP
	/*
	 * The APs wait in ap_wait_for_paging() for the page table of VM. The
	 * kernel reaches the APICs through its direct map, thus their
	 * addresses do not change here.
	 */
	barrier();
	wait_for_APs_to_finish_booting(caller);
#endif

#ifdef USE_WATCHDOG
	/*
	 * Start the watchdog when the page table of VM is in use: the NMI
	 * handler must find the local APIC at its final address.
	 */
	if (watchdog_enabled)
		x86_watchdog_start();
#endif

	return OK;
}

void release_address_space(struct proc *pr)
{
	pr->p_seg.p_cr3_v = NULL;
}

/* computes a checksum of a buffer of a given length. The byte sum must be zero */
int platform_tbl_checksum_ok(void *ptr, unsigned int length)
{
	u8_t total = 0;
	unsigned int i;
	for (i = 0; i < length; i++)
		total += ((unsigned char *)ptr)[i];
	return !total;
}

int platform_tbl_ptr(phys_bytes start,
					phys_bytes end,
					unsigned increment,
					void * buff,
					unsigned size,
					phys_bytes * phys_addr,
					int ((* cmp_f)(void *)))
{
	phys_bytes addr;

	for (addr = start; addr < end; addr += increment) {
		memcpy(buff, PHYS_TO_VIR(addr), size);
		if (cmp_f(buff)) {
			if (phys_addr)
				*phys_addr = addr;
			return 1;
		}
	}
	return 0;
}
