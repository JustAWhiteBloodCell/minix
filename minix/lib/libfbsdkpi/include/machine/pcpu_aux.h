/*
 * libfbsdkpi: the shim gives the current thread. A process does not have
 * the per-CPU area (%gs) of the FreeBSD kernel. This file replaces
 * sys/amd64/include/pcpu_aux.h.
 */
#ifndef _MACHINE_PCPU_AUX_H_
#define	_MACHINE_PCPU_AUX_H_

#ifndef _SYS_PCPU_H_
#error "Do not include machine/pcpu_aux.h directly"
#endif

struct thread	*fbsdkpi_curthread(void) __pure2;

#define	curthread		(fbsdkpi_curthread())
#define	curpcb			(&curthread->td_md.md_pcb)

#endif	/* _MACHINE_PCPU_AUX_H_ */
