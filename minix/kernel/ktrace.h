#ifndef KTRACE_H
#define KTRACE_H

/*
 * Kernel event trace. Each CPU writes events into its own ring of
 * KTR_ENTRIES entries; a new event replaces the oldest event. The kernel
 * writes an event only if the class of the event is set in ktr_mask (boot
 * parameter "ktrace", for example ktrace=0x1f). The rings are in the
 * memory of the kernel: "mxh inspect --timeline" reads them from a capture
 * and shows the events of all CPUs in the order of their time stamps.
 *
 * The harness reads the KTRC_ and KTR_EV_ values from this file: keep each
 * value on one #define line.
 */

/* The classes of events: the bits of ktr_mask. */
#define KTRC_SCHED	0x01	/* run queues, switches to user, idle */
#define KTRC_IPI	0x02	/* IPIs and the requests to other CPUs */
#define KTRC_LOCK	0x04	/* the wait for the big kernel lock */
#define KTRC_RTS	0x08	/* changes of the RTS flags */
#define KTRC_CALL	0x10	/* IPC calls and kernel calls */

/* The events, with their arguments a, b, c and d. */
#define KTR_EV_ENQUEUE	1	/* endpoint, CPU of the queue, priority */
#define KTR_EV_DEQUEUE	2	/* endpoint, CPU of the queue, RTS flags */
#define KTR_EV_SWITCH	3	/* endpoint: the CPU returns to this process */
#define KTR_EV_IDLE	4	/* the CPU halts */
#define KTR_EV_WAKE	5	/* the CPU leaves the halt: 1 if it was idle */
#define KTR_EV_IPI_SEND	6	/* target CPU, request flags, endpoint */
#define KTR_EV_IPI_DONE	7	/* target CPU, wait cycles: request finished */
#define KTR_EV_IPI_TASK	8	/* request flags, endpoint: request done here */
#define KTR_EV_IPI_RECV	9	/* endpoint of the current process */
#define KTR_EV_LOCK	10	/* wait cycles, endpoint that enters */
#define KTR_EV_RTS_SET	11	/* endpoint, flags set, new RTS flags */
#define KTR_EV_RTS_UNSET 12	/* endpoint, flags cleared, new RTS flags */
#define KTR_EV_IPC	13	/* call, caller, other endpoint */
#define KTR_EV_KCALL	14	/* call number, caller, 1 if the call ran in shared
				 * mode of the big kernel lock */
#define KTR_EV_HOLD	15	/* hold cycles, cycles to do_ipc(), cycles of
				 * do_ipc(), cycles to pick and prepare */
#define KTR_EV_FAST	16	/* call, 1 if the fast path did the call, 0 if
				 * the slow path does it */
#define KTR_EV_PUSH	17	/* endpoint, idle CPU it goes to, priority */

#define KTR_ENTRIES	1024	/* entries of each ring: a power of 2 */

#ifndef __ASSEMBLY__

struct ktr_entry {
	u64_t tsc;		/* time stamp counter of the CPU */
	u32_t type;		/* KTR_EV_ */
	int a, b, c, d;		/* arguments of the event */
	u32_t pad;		/* 32 bytes for each entry */
};

extern unsigned ktr_mask;

void ktr_init(void);
void ktr_log(unsigned type, int a, int b, int c, int d);

#define KTR(cls, type, a, b, c, d)					\
	do {								\
		if (ktr_mask & (cls))					\
			ktr_log((type), (a), (b), (c), (d));		\
	} while (0)

#endif /* __ASSEMBLY__ */

#endif /* KTRACE_H */
