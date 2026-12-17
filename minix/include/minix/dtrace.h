/*
 * The interface between the kernel and the dtrace driver.
 *
 * The kernel has a small set of probes. When the driver enables a probe, the
 * kernel writes a record each time that the probe fires, into a ring buffer
 * of the CPU. The driver reads the records with SYS_DTRACE and gives them to
 * the DTrace framework. A disabled probe costs one load and one branch.
 */
#ifndef _MINIX_DTRACE_H
#define _MINIX_DTRACE_H

#include <sys/types.h>
#include <stdint.h>

/* The kernel probes. */
#define DTK_IPC_SEND		0	/* a message goes to a process */
#define DTK_IPC_RECEIVE		1	/* a process gets a message */
#define DTK_IPC_NOTIFY		2	/* a notification is sent */
#define DTK_IPC_KCALL		3	/* a kernel call starts */
#define DTK_IPC_KRESULT		4	/* a kernel call ends */
#define DTK_PROFILE_TICK	5	/* a clock tick of a CPU */
#define DTK_NPROBES		6

#define DTK_NARGS		5	/* arguments of a record */
#define DTK_NAMELEN		16	/* length of the process name */
#define DTK_KSTACK		8	/* kernel frames of a record */
#define DTK_USTACK		16	/* user frames of a record */

/*
 * The flags of an enabled probe (DTRACE_ENABLE). With DTKE_KSTACK and
 * DTKE_USTACK, the kernel also writes the stacks into the record when the
 * probe fires: the D actions stack() and ustack() run later, in the
 * driver, when the stacks have changed.
 */
#define DTKE_ON			0x01	/* write records */
#define DTKE_KSTACK		0x02	/* with the kernel stack */
#define DTKE_USTACK		0x04	/* with the user stack */

/*
 * A probe record. dr_endpt and dr_name tell the process of the probe: for
 * DTK_IPC_RECEIVE the process that gets the message, for the other IPC
 * probes the process that makes the call, for DTK_PROFILE_TICK the process
 * that the clock tick stopped.
 */
struct dtk_record {
	uint64_t	dr_tsc;			/* time stamp counter */
	uint32_t	dr_probe;		/* DTK_ number */
	int32_t		dr_endpt;		/* endpoint of the process */
	uint32_t	dr_cpu;			/* CPU of the probe */
	uint32_t	dr_flags;		/* DTKF_ flags */
	uint64_t	dr_arg[DTK_NARGS];
	char		dr_name[DTK_NAMELEN];
	uint32_t	dr_nkstack;		/* frames in dr_kstack */
	uint32_t	dr_nustack;		/* frames in dr_ustack */
	uint64_t	dr_kstack[DTK_KSTACK];	/* kernel return addresses */
	uint64_t	dr_ustack[DTK_USTACK];	/* user PC, return addresses */
};

/* dr_flags */
#define DTKF_KERNEL		0x01	/* the tick stopped the kernel */
#define DTKF_UFAULT		0x02	/* a user frame was not readable */

/* The number of records in the ring buffer of each CPU. */
#define DTK_RING_SIZE		1024

/* Requests of SYS_DTRACE. */
#define DTRACE_INFO		1	/* give the CPUs and the TSC frequency */
#define DTRACE_ENABLE		2	/* set the DTKE_ flags of a probe */
#define DTRACE_READ		3	/* copy the records of a CPU */

#endif /* _MINIX_DTRACE_H */
