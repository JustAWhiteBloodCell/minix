/* The kernel call implemented in this file:
 *   m_type:	SYS_DTRACE
 *
 * The parameters for this kernel call are:
 *   m_lsys_krn_sys_dtrace.request	(DTRACE_INFO, DTRACE_ENABLE, DTRACE_READ)
 *   m_lsys_krn_sys_dtrace.probe	(DTRACE_ENABLE: the DTK_ probe)
 *   m_lsys_krn_sys_dtrace.enable	(DTRACE_ENABLE: the DTKE_ flags)
 *   m_lsys_krn_sys_dtrace.cpu		(DTRACE_READ: the CPU)
 *   m_lsys_krn_sys_dtrace.addr		(DTRACE_READ: the buffer of the caller)
 *   m_lsys_krn_sys_dtrace.count	(DTRACE_READ: the buffer size in records)
 *
 * This file also has the ring buffers of the kernel probes and dtk_fire().
 */

#include "kernel/system.h"
#include "kernel/dtrace.h"
#include "arch_proto.h"	/* K_STACK_SIZE */
#include <minix/minlib.h>
#include <string.h>

#if USE_DTRACE

volatile u8_t dtk_enabled[DTK_NPROBES];

/*
 * The dtrace driver reads the rings at each clock tick. A burst of records
 * can fill a ring in less time. Thus when a ring becomes half full, the
 * kernel sends a clock notification to the driver at the next return to
 * user mode, and the driver reads the rings at once.
 */
static endpoint_t dtk_consumer = NONE;	/* the dtrace driver */
static volatile int dtk_wakeup;		/* a ring is half full */

/*
 * The ring buffer of a CPU. Only its CPU writes records; SYS_DTRACE reads
 * them. Both run with the kernel lock.
 */
static struct dtk_ring {
	u32_t			head;	/* records written */
	u32_t			tail;	/* records read */
	u32_t			drops;	/* records lost: the ring was full */
	struct dtk_record	rec[DTK_RING_SIZE];
} dtk_rings[CONFIG_MAX_CPUS];

static unsigned
dtk_ncpus(void)
{
#ifdef CONFIG_SMP
	return ncpus;
#else
	return 1;
#endif
}

/*===========================================================================*
 *				Stacks					     *
 *===========================================================================*/
/*
 * The kernel stack: the return addresses of the frames above dtk_fire().
 * The walk follows the frame pointers and stays in the kernel stack of the
 * first frame (the kernel stacks are aligned to K_STACK_SIZE).
 */
static unsigned
dtk_kstack(uint64_t *pcs, unsigned max)
{
	vir_bytes fp = (vir_bytes) __builtin_frame_address(0);
	vir_bytes base = fp & ~((vir_bytes) K_STACK_SIZE - 1);
	vir_bytes top = base + K_STACK_SIZE;
	unsigned n = 0;

	while (n < max && fp >= base && fp + 2 * sizeof(reg_t) <= top &&
	    fp % sizeof(reg_t) == 0) {
		reg_t *frame = (reg_t *) fp;

		if (frame[1] == 0)
			break;
		pcs[n++] = frame[1];
		if (frame[0] <= fp)	/* the stack grows down */
			break;
		fp = frame[0];
	}
	return n;
}

/*
 * The user stack of p: the program counter, then the return addresses of
 * the frames. The walk follows the frame pointers of the saved user
 * context; code without frame pointers ends the walk early. The kernel
 * reads each frame with the page table of p: a page that is not present
 * ends the walk (DTKF_UFAULT), and the kernel does not ask VM for it.
 */
static unsigned
dtk_ustack(const struct proc *p, uint64_t *pcs, unsigned max, u32_t *flags)
{
	vir_bytes fp = p->p_reg.fp;
	reg_t frame[2];
	unsigned n = 0;

	if (iskernelp(p) || max == 0)
		return 0;
	pcs[n++] = p->p_reg.pc;
	while (n < max && fp != 0) {
		if (fp % sizeof(reg_t) != 0 ||
		    data_copy(p->p_endpoint, fp, KERNEL, (vir_bytes) frame,
		    sizeof(frame)) != OK) {
			*flags |= DTKF_UFAULT;
			break;
		}
		if (frame[1] == 0)
			break;
		pcs[n++] = frame[1];
		if (frame[0] <= fp)	/* the stack grows down */
			break;
		fp = frame[0];
	}
	return n;
}

/*===========================================================================*
 *				dtk_fire				     *
 *===========================================================================*/
void
dtk_fire(int id, const struct proc *p, u32_t flags, u64_t a0, u64_t a1,
	u64_t a2, u64_t a3, u64_t a4)
{
	struct dtk_ring *ring = &dtk_rings[cpuid];
	struct dtk_record *rec;

	if (ring->head - ring->tail >= DTK_RING_SIZE) {
		ring->drops++;
		return;
	}
	rec = &ring->rec[ring->head % DTK_RING_SIZE];
	read_tsc_64(&rec->dr_tsc);
	rec->dr_probe = id;
	rec->dr_endpt = p->p_endpoint;
	rec->dr_cpu = cpuid;
	rec->dr_flags = flags;
	rec->dr_arg[0] = a0;
	rec->dr_arg[1] = a1;
	rec->dr_arg[2] = a2;
	rec->dr_arg[3] = a3;
	rec->dr_arg[4] = a4;
	memcpy(rec->dr_name, p->p_name, DTK_NAMELEN);
	rec->dr_name[DTK_NAMELEN - 1] = '\0';
	rec->dr_nkstack = (dtk_enabled[id] & DTKE_KSTACK) ?
	    dtk_kstack(rec->dr_kstack, DTK_KSTACK) : 0;
	rec->dr_nustack = (dtk_enabled[id] & DTKE_USTACK) ?
	    dtk_ustack(p, rec->dr_ustack, DTK_USTACK, &rec->dr_flags) : 0;
	ring->head++;
	if (ring->head - ring->tail == DTK_RING_SIZE / 2)
		dtk_wakeup = 1;
}

/*===========================================================================*
 *				dtk_notify				     *
 *===========================================================================*/
/* Tell if a ring is half full: then dtk_notify() must wake up the consumer. */
int
dtk_pending(void)
{
	return dtk_wakeup;
}

void
dtk_notify(void)
{
	int proc_nr;

	if (!dtk_wakeup)
		return;
	dtk_wakeup = 0;
	if (dtk_consumer != NONE && isokendpt(dtk_consumer, &proc_nr))
		mini_notify(proc_addr(CLOCK), dtk_consumer);
}

/*===========================================================================*
 *				dtk_read				     *
 *===========================================================================*/
static int
dtk_read(struct proc *caller, unsigned cpu, vir_bytes addr, int count,
	int *copied, u32_t *drops)
{
	struct dtk_ring *ring;
	u32_t n, first, part;
	int r;

	if (cpu >= dtk_ncpus() || count < 0)
		return EINVAL;
	ring = &dtk_rings[cpu];
	n = ring->head - ring->tail;
	if (n > (u32_t)count)
		n = count;

	/* Copy in at most two parts: the ring can wrap. */
	first = ring->tail % DTK_RING_SIZE;
	part = MIN(n, DTK_RING_SIZE - first);
	if (part > 0 && (r = data_copy_vmcheck(caller, KERNEL,
	    (vir_bytes)&ring->rec[first], caller->p_endpoint, addr,
	    part * sizeof(struct dtk_record))) != OK)
		return r;
	if (n > part && (r = data_copy_vmcheck(caller, KERNEL,
	    (vir_bytes)&ring->rec[0], caller->p_endpoint,
	    addr + part * sizeof(struct dtk_record),
	    (n - part) * sizeof(struct dtk_record))) != OK)
		return r;

	ring->tail += n;
	*copied = n;
	*drops = ring->drops;
	ring->drops = 0;
	return OK;
}

/*===========================================================================*
 *				do_dtrace				     *
 *===========================================================================*/
int
do_dtrace(struct proc *caller, message *m_ptr)
{
	mess_lsys_krn_sys_dtrace req = m_ptr->m_lsys_krn_sys_dtrace;
	int r, copied;
	u32_t drops;

	switch (req.request) {
	case DTRACE_INFO:
		memset(&m_ptr->m_krn_lsys_sys_dtrace, 0,
		    sizeof(m_ptr->m_krn_lsys_sys_dtrace));
		m_ptr->m_krn_lsys_sys_dtrace.freq = cpu_get_freq(0);
		m_ptr->m_krn_lsys_sys_dtrace.ncpu = dtk_ncpus();
		m_ptr->m_krn_lsys_sys_dtrace.nprobes = DTK_NPROBES;
		m_ptr->m_krn_lsys_sys_dtrace.hz = system_hz;
		return OK;

	case DTRACE_ENABLE:
		if (req.probe < 0 || req.probe >= DTK_NPROBES)
			return EINVAL;
		dtk_enabled[req.probe] = req.enable &
		    (DTKE_ON | DTKE_KSTACK | DTKE_USTACK);
		if (dtk_enabled[req.probe] != 0)
			dtk_enabled[req.probe] |= DTKE_ON;
		dtk_consumer = caller->p_endpoint;
		return OK;

	case DTRACE_READ:
		if ((r = dtk_read(caller, req.cpu, req.addr, req.count,
		    &copied, &drops)) != OK)
			return r;
		memset(&m_ptr->m_krn_lsys_sys_dtrace, 0,
		    sizeof(m_ptr->m_krn_lsys_sys_dtrace));
		m_ptr->m_krn_lsys_sys_dtrace.count = copied;
		m_ptr->m_krn_lsys_sys_dtrace.drops = drops;
		return OK;

	default:
		return EINVAL;
	}
}

#endif /* USE_DTRACE */
