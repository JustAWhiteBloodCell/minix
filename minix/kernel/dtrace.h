#ifndef DTRACE_H
#define DTRACE_H

/*
 * The kernel probes of DTrace. See <minix/dtrace.h>. DTK_PROBE() writes a
 * record for probe id only if the dtrace driver enabled the probe.
 */
#include <minix/dtrace.h>

#if USE_DTRACE
extern volatile u8_t dtk_enabled[DTK_NPROBES];

void dtk_fire(int id, const struct proc *p, u32_t flags, u64_t a0, u64_t a1,
	u64_t a2, u64_t a3, u64_t a4);
void dtk_notify(void);
int dtk_pending(void);

#define DTK_PROBE(id, p, a0, a1, a2, a3, a4) do {			\
	if (__predict_false(dtk_enabled[(id)]))				\
		dtk_fire((id), (p), 0, (a0), (a1), (a2), (a3), (a4));	\
} while (0)
#else
#define DTK_PROBE(id, p, a0, a1, a2, a3, a4) do { } while (0)
#define dtk_notify() do { } while (0)
#define dtk_pending() 0
#endif

/* Record the message of type 'type' from 'from' to 'to', for process 'p'. A
 * thread of a LEADER_IPC service gives the endpoint of its service, as in the
 * messages that the processes see: which thread has the message is not a
 * property of the message.
 */
#define dtk_message(id, p, from, to, type, call)			\
	DTK_PROBE(id, p, ipc_proc(from)->p_endpoint,			\
	    ipc_proc(to)->p_endpoint, type, call, 0)

#endif /* DTRACE_H */
