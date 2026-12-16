/*
 * The kernel hooks of DTrace. In MINIX the kernel gives the probe records
 * to the dtrace driver; the driver has no hooks in other code. Thus only
 * the variables that the framework sets are here.
 */
#ifndef _DTRACE_MINIX_DTRACE_BSD_H_
#define _DTRACE_MINIX_DTRACE_BSD_H_

#include <minix_kern.h>

struct trapframe;

typedef int (*dtrace_trap_func_t)(struct trapframe *, u_int);
typedef int (*dtrace_invop_func_t)(uintptr_t, uintptr_t *, uintptr_t);
typedef void (*dtrace_doubletrap_func_t)(void);
typedef void (*dtrace_vtime_switch_func_t)(struct lwp *);
typedef void (*dtrace_fork_func_t)(struct proc *, struct proc *);
typedef void (*dtrace_execexit_func_t)(struct proc *);

extern dtrace_trap_func_t		dtrace_trap_func;
extern dtrace_invop_func_t		dtrace_invop_func;
extern dtrace_doubletrap_func_t		dtrace_doubletrap_func;
extern int				dtrace_vtime_active;
extern dtrace_vtime_switch_func_t	dtrace_vtime_switch_func;
extern dtrace_fork_func_t		dtrace_fasttrap_fork;
extern dtrace_execexit_func_t		dtrace_fasttrap_exec;
extern dtrace_execexit_func_t		dtrace_fasttrap_exit;

#endif /* _DTRACE_MINIX_DTRACE_BSD_H_ */
