/*
 * Memory calls of the FreeBSD shim: mmap, munmap, mprotect and the advice
 * calls.
 */
#include "shim.h"

#include <sys/mman.h>
#include <minix/callnr.h>
#include <minix/com.h>
#include <minix/vm.h>
#include <machine/vmparam.h>

/* The mmap flags of FreeBSD that differ from those of MINIX. */
#define FBSD_MAP_SHARED		0x0001
#define FBSD_MAP_PRIVATE	0x0002
#define FBSD_MAP_FIXED		0x0010
#define FBSD_MAP_STACK		0x0400
#define FBSD_MAP_NOSYNC		0x0800
#define FBSD_MAP_ANON		0x1000
#define FBSD_MAP_GUARD		0x2000
#define FBSD_MAP_EXCL		0x4000
#define FBSD_MAP_NOCORE		0x20000
#define FBSD_MAP_PREFAULT_READ	0x40000
#define FBSD_MAP_32BIT		0x80000
#define FBSD_MAP_ALIGNMENT_SHIFT 24
#define FBSD_MAP_ALIGNMENT_MASK	(0xffU << FBSD_MAP_ALIGNMENT_SHIFT)
#define FBSD_MAP_ALIGNED_SUPER	(1U << FBSD_MAP_ALIGNMENT_SHIFT)

#define FBSD_MAP_KNOWN	(FBSD_MAP_SHARED | FBSD_MAP_PRIVATE | FBSD_MAP_FIXED | \
	FBSD_MAP_STACK | FBSD_MAP_NOSYNC | FBSD_MAP_ANON | FBSD_MAP_GUARD | \
	FBSD_MAP_EXCL | FBSD_MAP_NOCORE | FBSD_MAP_PREFAULT_READ | \
	FBSD_MAP_32BIT | FBSD_MAP_ALIGNMENT_MASK)

/* The protection bits are the same; FreeBSD has PROT_MAX in bits 16 and
 * up, which MINIX does not have.
 */
#define FBSD_PROT_ALL		0x07

#define SUPERPAGE_SHIFT		21	/* 2 MiB pages */

static int
vm_map(vir_bytes addr, size_t len, int prot, int flags, int fd, off_t off,
	vir_bytes *ret)
{
	message m;
	uint64_t res;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_mmap.addr = (void *) addr;
	m.m_mmap.len = len;
	m.m_mmap.prot = prot;
	m.m_mmap.flags = flags;
	m.m_mmap.fd = fd;
	m.m_mmap.offset = off;
	m.m_mmap.forwhom = SELF;
	if ((r = shim_call(VM_PROC_NR, VM_MMAP, &m, &res)) != 0)
		return r;
	*ret = (vir_bytes) m.m_mmap.retaddr;
	return 0;
}

static int
vm_unmap(vir_bytes addr, size_t len)
{
	message m;
	uint64_t res;

	memset(&m, 0, sizeof(m));
	m.VMUM_ADDR = (void *) addr;
	m.VMUM_LEN = len;
	return shim_call(VM_PROC_NR, VM_MUNMAP, &m, &res);
}

/* Does the range of 'len' bytes at 'addr' touch the region of the shim? The
 * kernel takes a SYSCALL from that region as a MINIX call, so the program
 * must not map or unmap there.
 */
static int
in_shim_region(vir_bytes addr, size_t len)
{
	vir_bytes start = FBSD_SHIM_BASE & ~((vir_bytes) FBSD_SHIM_SIZE - 1);

	return addr < start + FBSD_SHIM_SIZE && addr + len > start;
}

/* mmap(void *addr, size_t len, int prot, int flags, int fd, off_t pos) */
int
sys_mmap(struct shim_frame *f)
{
	vir_bytes addr = f->rdi, ret, aligned, mask;
	size_t len = f->rsi, extra = 0;
	unsigned int fflags = (unsigned int) f->r10;
	int prot = (int) f->rdx & FBSD_PROT_ALL;
	int fd = (int) f->r8;
	off_t off = (off_t) f->r9;
	int flags, align, r;

	if (fflags & ~FBSD_MAP_KNOWN)
		return FBSD_EINVAL;
	if (len == 0)
		return FBSD_EINVAL;

	flags = fflags & (FBSD_MAP_SHARED | FBSD_MAP_PRIVATE | FBSD_MAP_FIXED);
	if (fflags & (FBSD_MAP_ANON | FBSD_MAP_GUARD)) {
		flags |= MAP_ANON;
		fd = -1;
		off = 0;
	}
	if (fflags & FBSD_MAP_GUARD) {
		/* A guard: address space that the program cannot use. */
		flags |= MAP_PRIVATE;
		prot = PROT_NONE;
	}

	if ((fflags & FBSD_MAP_FIXED) && in_shim_region(addr, len))
		return FBSD_EINVAL;

	/* FreeBSD replaces the pages at a fixed address, unless MAP_EXCL is
	 * set. MINIX does not replace them.
	 */
	if ((fflags & (FBSD_MAP_FIXED | FBSD_MAP_EXCL)) == FBSD_MAP_FIXED)
		(void) vm_unmap(addr, len);

	/* MINIX has no MAP_ALIGNED: map more, and unmap the pages before
	 * and after the aligned part.
	 */
	align = (fflags & FBSD_MAP_ALIGNMENT_MASK) >> FBSD_MAP_ALIGNMENT_SHIFT;
	if ((fflags & FBSD_MAP_ALIGNMENT_MASK) == FBSD_MAP_ALIGNED_SUPER)
		align = SUPERPAGE_SHIFT;
	if (align != 0 && !(fflags & FBSD_MAP_FIXED)) {
		if (align < 12 || align > 47)
			return FBSD_EINVAL;
		if (fd != -1)
			return FBSD_EINVAL;
		mask = ((vir_bytes) 1 << align) - 1;
		extra = mask + 1;
	}

	if ((r = vm_map(addr, len + extra, prot, flags, fd, off, &ret)) != 0)
		return r;

	if (extra != 0) {
		aligned = (ret + mask) & ~mask;
		if (aligned > ret)
			(void) vm_unmap(ret, aligned - ret);
		if (ret + len + extra > aligned + len)
			(void) vm_unmap(aligned + len,
			    ret + len + extra - (aligned + len));
		ret = aligned;
	}
	f->result = ret;
	return 0;
}

/* munmap(void *addr, size_t len) */
int
sys_munmap(struct shim_frame *f)
{
	if (in_shim_region(f->rdi, f->rsi))
		return FBSD_EINVAL;
	f->result = 0;
	return vm_unmap(f->rdi, f->rsi);
}

/* mprotect(void *addr, size_t len, int prot) */
int
sys_mprotect(struct shim_frame *f)
{
	message m;

	if (in_shim_region(f->rdi, f->rsi))
		return FBSD_EINVAL;
	memset(&m, 0, sizeof(m));
	m.m_mmap.addr = (void *) f->rdi;
	m.m_mmap.len = f->rsi;
	m.m_mmap.prot = (int) f->rdx & FBSD_PROT_ALL;
	return shim_call(VM_PROC_NR, VM_MPROTECT, &m, &f->result);
}

/* madvise(), minherit() and posix_fadvise() give advice only. */
int
sys_advice(struct shim_frame *f)
{
	f->result = 0;
	return 0;
}

#define FBSD_MS_ASYNC		0x0001
#define FBSD_MS_INVALIDATE	0x0002

/* msync(void *addr, size_t len, int flags). MS_SYNC is 0 on FreeBSD and
 * 4 on MINIX.
 */
int
sys_msync(struct shim_frame *f)
{
	message m;
	int flags = 0;

	if (f->rdx & ~(uint64_t) (FBSD_MS_ASYNC | FBSD_MS_INVALIDATE) ||
	    (f->rdi & (PAGE_SIZE - 1)) != 0)
		return FBSD_EINVAL;
	flags |= (f->rdx & FBSD_MS_ASYNC) ? MS_ASYNC : MS_SYNC;
	if (f->rdx & FBSD_MS_INVALIDATE)
		flags |= MS_INVALIDATE;
	memset(&m, 0, sizeof(m));
	m.m_mmap.addr = (void *) f->rdi;
	m.m_mmap.len = (size_t) f->rsi;
	m.m_mmap.flags = flags;
	return shim_call(VM_PROC_NR, VM_MSYNC, &m, &f->result);
}

/* mlock, munlock, mlockall and munlockall: MINIX-CS does not page out
 * memory, thus memory is always locked.
 */
int
sys_mlock(struct shim_frame *f)
{
	if (f->rdi + f->rsi < f->rdi)
		return FBSD_EINVAL;
	f->result = 0;
	return 0;
}

#define FBSD_MCL_CURRENT	0x0001
#define FBSD_MCL_FUTURE		0x0002

int
sys_mlockall(struct shim_frame *f)
{
	if (f->rdi == 0 ||
	    (f->rdi & ~(uint64_t) (FBSD_MCL_CURRENT | FBSD_MCL_FUTURE)))
		return FBSD_EINVAL;
	f->result = 0;
	return 0;
}

int
sys_munlockall(struct shim_frame *f)
{
	f->result = 0;
	return 0;
}
