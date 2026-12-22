/*
 * libfbsdkpi: the per-CPU data. A process does not have the per-CPU area
 * (%gs) of the FreeBSD kernel. The shim shows FreeBSD code one virtual CPU
 * (CPU 0): PCPU_GET() and DPCPU_GET() address one static struct pcpu, and
 * curthread is the struct thread of the POSIX thread. A critical section
 * (critical_enter()) excludes the other threads, as on a kernel with one
 * CPU. This file replaces sys/amd64/include/pcpu_aux.h.
 */
#ifndef _MACHINE_PCPU_AUX_H_
#define	_MACHINE_PCPU_AUX_H_

#ifndef _SYS_PCPU_H_
#error "Do not include machine/pcpu_aux.h directly"
#endif

extern struct pcpu fbsdkpi_pcpu;
struct thread	*fbsdkpi_curthread(void) __pure2;

#undef	get_pcpu
#undef	PCPU_GET
#undef	PCPU_ADD
#undef	PCPU_PTR
#undef	PCPU_SET
#define	get_pcpu()		(&fbsdkpi_pcpu)
#define	PCPU_PTR(member)	(&fbsdkpi_pcpu.pc_ ## member)
#define	PCPU_GET(member)	(fbsdkpi_pcpu.pc_ ## member)
#define	PCPU_ADD(member, val)	(fbsdkpi_pcpu.pc_ ## member += (val))
#define	PCPU_SET(member, val)	(fbsdkpi_pcpu.pc_ ## member = (val))

#define	curthread		(fbsdkpi_curthread())
#define	curpcb			(&curthread->td_md.md_pcb)

/*
 * The per-CPU allocations (UMA_ZONE_PCPU) have one element, for the virtual
 * CPU: the address of the element is the address of the allocation.
 */
#undef	zpcpu_offset
#undef	zpcpu_offset_cpu
#undef	zpcpu_base_to_offset
#undef	zpcpu_offset_to_base
#undef	zpcpu_add
#undef	zpcpu_sub
#define	zpcpu_offset()		((uintptr_t)0)
#define	zpcpu_offset_cpu(cpu)	((uintptr_t)0 * (cpu))
#define	zpcpu_base_to_offset(base) ((void *)(base))
#define	zpcpu_offset_to_base(base) ((void *)(base))
#define	zpcpu_add(base, n)	do {					\
	critical_enter();						\
	*(base) += (n);							\
	critical_exit();						\
} while (0)
#define	zpcpu_sub(base, n)	do {					\
	critical_enter();						\
	*(base) -= (n);							\
	critical_exit();						\
} while (0)

#endif	/* _MACHINE_PCPU_AUX_H_ */
