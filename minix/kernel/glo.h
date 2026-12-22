#ifndef GLO_H
#define GLO_H

/* Global variables used in the kernel. This file contains the declarations;
 * storage space for the variables is allocated in table.c, because EXTERN is
 * defined as extern unless the _TABLE definition is seen. We rely on the 
 * compiler's default initialization (0) for several global variables. 
 */
#ifdef _TABLE
#undef EXTERN
#define EXTERN
#endif

#include <minix/config.h>
#include <minix/ipcconst.h>
#include <machine/archtypes.h>
#include "archconst.h"
#include "config.h"
#include "debug.h"

/* Kernel information structures. This groups vital kernel information. */
extern struct kinfo kinfo;		  /* kernel information for services */
extern struct machine machine;		  /* machine info for services */
extern struct kmessages kmessages;  	  /* diagnostic messages in kernel */
extern struct loadinfo loadinfo;	  /* status of load average */
extern struct kuserinfo kuserinfo;	  /* kernel information for users */
extern struct arm_frclock arm_frclock;	  /* ARM free-running timer info */
extern struct kclockinfo kclockinfo;	  /* clock information */
extern struct minix_timepage ktimepage;	  /* time page of the processes */
extern struct lwpctl klwpctl[NR_PROCS];	  /* CPU of each process slot */
extern struct minix_kerninfo minix_kerninfo;

EXTERN struct k_randomness krandom; 	/* gather kernel random information */

EXTERN vir_bytes minix_kerninfo_user;

#define kmess kmessages
#define kloadinfo loadinfo

#define system_hz (kclockinfo.hz)		/* HZ value (alias) */

/* Process scheduling information and the kernel reentry count. */
EXTERN struct proc *vmrequest;  /* first process on vmrequest queue */
EXTERN unsigned lost_ticks;	/* clock ticks counted outside clock task */
EXTERN char *ipc_call_names[IPCNO_HIGHEST+1]; /* human-readable call names */
/* For each CPU, the process that made the kernel call or the IPC call of the
 * kernel entry: it pays for the kernel time.
 */
EXTERN struct proc *kbill_kcall[CONFIG_MAX_CPUS];
EXTERN struct proc *kbill_ipc[CONFIG_MAX_CPUS];

/* Interrupt related variables. */
EXTERN irq_hook_t irq_hooks[NR_IRQ_HOOKS];	/* hooks for general use */
EXTERN int irq_actids[NR_IRQ_VECTORS];		/* IRQ ID bits active */
EXTERN int irq_use;				/* map of all in-use irq's */

/* Miscellaneous. */
EXTERN int verboseboot;			/* verbose boot, init'ed in cstart */
EXTERN int config_user_exceptions;	/* report exceptions of user processes */

#if DEBUG_TRACE
EXTERN int verboseflags;
#endif

EXTERN int config_no_tickless;	/* the boot CPU takes each tick when idle */
#ifdef USE_APIC
EXTERN int config_no_apic; /* optionally turn off apic */
EXTERN int config_no_x2apic; /* use the xAPIC mode, not the x2APIC mode */
#ifdef CONFIG_SMP
EXTERN int config_ipc_fast;	/* the IPC fast path in shared mode (ipc_fast) */
EXTERN int config_no_ipc_affinity; /* a client does not go to the CPU of its server */
EXTERN int config_idle_poll_us;	/* an idle CPU polls this time before it halts */
#endif
EXTERN int config_apic_timer_x; /* apic timer slowdown factor */
#endif

EXTERN u64_t cpu_hz[CONFIG_MAX_CPUS];

#define cpu_set_freq(cpu, freq)	do {cpu_hz[cpu] = freq;} while (0)
#define cpu_get_freq(cpu)	cpu_hz[cpu]

#ifdef CONFIG_SMP
EXTERN int config_no_smp; /* optionally turn off SMP */
#endif

/* VM */
EXTERN int vm_running;
EXTERN int catch_pagefaults;
EXTERN int kernel_may_alloc;

/* Variables that are initialized elsewhere are just extern here. */
extern struct boot_image image[NR_BOOT_PROCS]; 	/* system image processes */

EXTERN volatile int serial_debug_active;

EXTERN struct cpu_info cpu_info[CONFIG_MAX_CPUS];

/* BKL stats */
EXTERN u64_t kernel_ticks[CONFIG_MAX_CPUS];
EXTERN u64_t bkl_ticks[CONFIG_MAX_CPUS];
EXTERN unsigned bkl_tries[CONFIG_MAX_CPUS];
/* The time stamps of a hold of the big kernel lock (the KTR_EV_HOLD event):
 * BKL_MARK_LOCK when the CPU takes the lock, BKL_MARK_SWITCH when
 * switch_to_user() starts, BKL_MARK_FINISH when it has prepared the process.
 */
#define BKL_MARK_LOCK	0
#define BKL_MARK_SWITCH	1
#define BKL_MARK_FINISH	2
#define BKL_MARK_CALL	3
EXTERN u64_t bkl_mark[CONFIG_MAX_CPUS][4];
EXTERN unsigned bkl_succ[CONFIG_MAX_CPUS];

/* Feature flags */
EXTERN int minix_feature_flags;

#endif /* GLO_H */
