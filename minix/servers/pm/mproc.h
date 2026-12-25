/* This table has one slot per process.  It contains all the process management
 * information for each process.  Among other things, it defines the text, data
 * and stack segments, uids and gids, and various flags.  The kernel and file
 * systems have tables that are also indexed by process, with the contents
 * of corresponding slots referring to the same process in all three.
 */
#include <limits.h>
#include <minix/timers.h>
#include <signal.h>

#include <sys/cdefs.h>

/* Needs to be included here, for 'ps' etc */
#include "const.h"

/*
 * The per-process sigaction structures are stored outside of the mproc table,
 * so that the MIB service can avoid pulling them in, as they account for
 * roughly 80% of the per-process state.
 */
typedef struct sigaction ixfer_sigaction;
EXTERN ixfer_sigaction mpsigact[NR_PROCS][_NSIG];

/* The origin of each signal of a process, for the siginfo_t of a handler of
 * SA_SIGINFO. The entries are in the slot of the leader of the process, and
 * outside of the mproc table for the same reason as mpsigact.
 */
struct sigorigin {
  int so_code;			/* si_code: SI_USER, or SI_NOINFO */
  pid_t so_pid;			/* si_pid: the sender of kill() */
  uid_t so_uid;			/* si_uid: the real user ID of the sender */
  intptr_t so_value;		/* si_value: the value of sigqueue() */
};
EXTERN struct sigorigin mpsigorigin[NR_PROCS][_NSIG];

/* A list of supplemental groups. The slots with the same list share one set,
 * and each slot has a reference to its set. Set 0 has no groups and no
 * reference count. The sets are outside of the mproc table, because a set
 * takes 4 KB and MIB copies the table.
 */
#define NR_GROUPSETS	256
struct groupset {
  int gs_refs;			/* slots that have this set */
  int gs_ngroups;		/* number of groups in gs_groups */
  gid_t gs_groups[NGROUPS_MAX];	/* the groups */
};
EXTERN struct groupset groupsets[NR_GROUPSETS];
#define MP_NGROUPS(rmp)	(groupsets[(rmp)->mp_groupset].gs_ngroups)
#define MP_GROUPS(rmp)	(groupsets[(rmp)->mp_groupset].gs_groups)

EXTERN struct mproc {
  unsigned char mp_exitstatus;	/* storage for status when process exits */
  mess_lc_pm_exec mp_exec_req;	/* EXEC_WAIT: the exec call of a slot */
  int mp_exec_caller;		/* EXEC_WAIT: the slot that called exec */
  char mp_exec_check;		/* EXEC_WAIT: VFS checks the executable */
  char mp_exec_ready;		/* EXEC_WAIT: the leader is out of its call */
  unsigned char mp_sigstatus;	/* signal # and core flag of killed procs */
  char mp_eventsub;		/* process event subscriber, or NO_EVENTSUB */
  char mp_reaper;		/* leader: the process is a reaper */
  pid_t mp_pid;			/* process id */
  endpoint_t mp_endpoint;	/* kernel endpoint id */
  pid_t mp_procgrp;		/* pid of process group (used for signals) */
  pid_t mp_session;		/* pid of session leader */
  pid_t mp_tpgid;		/* session leader: the foreground group of the
				 * controlling terminal, or 0 */
  pid_t mp_wpid;		/* pid this process is waiting for */
  int mp_woptions;		/* options of the WAIT4 call (WUNTRACED) */
  unsigned char mp_stopsig;	/* leader: signal that stopped the process */
  endpoint_t mp_job_driver;	/* leader: terminal driver that keeps a
				 * request of the stopped process, or NONE */
  char mp_execed;		/* leader: the process did exec after fork */
  vir_bytes mp_waddr;		/* struct rusage address while waiting */
  int mp_parent;		/* index of parent process */
  int mp_tracer;		/* index of tracer process, or NO_TRACER */

  /* Child user and system times. Accounting done on child exit. */
  clock_t mp_child_utime;	/* cumulative user time of children */
  clock_t mp_child_stime;	/* cumulative sys time of children */

  /* Real, effective, and saved user and group IDs. */
  uid_t mp_realuid;		/* process' real uid */
  uid_t mp_effuid;		/* process' effective uid */
  uid_t mp_svuid;		/* process' saved uid */
  gid_t mp_realgid;		/* process' real gid */
  gid_t mp_effgid;		/* process' effective gid */
  gid_t mp_svgid;		/* process' saved gid */

  /* Supplemental groups. */
  int mp_groupset;		/* the set of groups, in groupsets */

  /* Signal handling information. */
  sigset_t mp_ignore;		/* 1 means ignore the signal, 0 means don't */
  sigset_t mp_catch;		/* 1 means catch the signal, 0 means don't */
  sigset_t mp_sigmask;		/* signals to be blocked */
  sigset_t mp_kqsigs;		/* leader: signals that kqueues watch (VFS) */
  unsigned int mp_sigcount;	/* VFS_PM_UNPAUSE messages for this slot */
  sigset_t mp_sigmask2;		/* saved copy of mp_sigmask */
  sigset_t mp_sigpending;	/* pending signals to be handled */
  sigset_t mp_ksigpending;	/* bitmap for pending signals from the kernel */
  sigset_t mp_sigtrace;		/* signals to hand to tracer first */
  ixfer_sigaction *mp_sigact;	/* as in sigaction(2), pointer into mpsigact */
  vir_bytes mp_sigreturn; 	/* address of C library __sigreturn function */
  stack_t mp_sigaltstack;	/* alternate signal stack of this thread */
  minix_timer_t mp_timer;	/* watchdog timer for alarm(2), setitimer(2) */
  minix_timer_t mp_wait_timer;	/* time-out of a park or a sigtimedwait */
  sigset_t mp_sigwait;		/* signals that SIGWAITING waits for */
  clock_t mp_interval[NR_ITIMERS];	/* setitimer(2) repetition intervals */
  clock_t mp_started;		/* when the process was started, for ps(1) */

  unsigned mp_flags;		/* flag bits */
  int mp_busy;			/* a fork or the end of the memory is not
				 * complete; see vm_call_begin() */
  int mp_vm_closing;		/* VM_CLOSE_*: VM closes the files of the
				 * mappings; see exit_restart() */
  unsigned mp_trace_flags;	/* trace options */
  message mp_reply;		/* reply message to be sent to one */

  /* Process execution frame. Both fields are used by procfs. */
  vir_bytes mp_frame_addr;	/* ptr to proc's initial stack arguments */
  size_t mp_frame_len;		/* size of proc's initial stack arguments */
  vir_bytes mp_shim;		/* entry of the FreeBSD shim, or 0 */

  /* Scheduling priority. */
  signed int mp_nice;		/* nice is PRIO_MIN..PRIO_MAX, standard 0. */

  /* User space scheduling */
  endpoint_t mp_scheduler;	/* scheduler endpoint id */

  char mp_name[PROC_NAME_LEN];	/* process name */

  /* RLIMIT_CORE, kept in the slot of the leader. With a soft limit of 0,
   * a signal ends the process without a core file. PM does not make a core
   * file smaller for other values.
   */
  uint64_t mp_core_cur;
  uint64_t mp_core_max;

  /* Threads. A process is a group of slots: the leader and its threads. */
  int mp_leader;		/* THREAD: slot of the leader */
  int mp_threads;		/* leader: number of THREAD slots */
  int mp_creator;		/* slot that waits for the fork or thread reply */
  mess_lc_pm_thread mp_thread_start; /* THREAD: registers until it runs */

  int mp_magic;			/* sanity check, MP_MAGIC */
} mproc[NR_PROCS];

/* All slots in use, in the order of their numbers. The loop can free the slot of
 * 'rmp', and 'rmp' is NULL at its end. Slots in use are a small part of the
 * table: a loop that reads all slots makes each signal and each exit slow.
 */
#define FOR_EACH_PROC(rmp) \
	for ((rmp) = proc_next(NULL); (rmp) != NULL; (rmp) = proc_next(rmp))

/* Flag values */
#define IN_USE		0x00001	/* set when 'mproc' slot in use */
#define WAITING		0x00002	/* set by WAIT4 system call */
#define ZOMBIE		0x00004	/* waiting for parent to issue WAIT4 call */
#define PROC_STOPPED	0x00008	/* process is stopped in the kernel */
#define ALARM_ON	0x00010	/* set when SIGALRM timer started */
#define EXITING		0x00020	/* set by EXIT, process is now exiting */
#define TOLD_PARENT	0x00040	/* parent wait() completed, ZOMBIE off */
#define TRACE_STOPPED	0x00080	/* set if process stopped for tracing */
#define SIGSUSPENDED	0x00100	/* set by SIGSUSPEND system call */
#define JOB_CONTINUED	0x00200	/* leader: the parent did not see the continue */
#define VFS_CALL       	0x00400	/* set if waiting for VFS (normal calls) */
#define NEW_PARENT	0x00800	/* the creator is gone; no reply after VFS call */
#define UNPAUSED	0x01000	/* VFS has replied to unpause request */
#define PRIV_PROC	0x02000	/* system process, special privileges */
#define PARTIAL_EXEC	0x04000	/* process got a new map but no content */
#define TRACE_EXIT	0x08000	/* tracer is forcing this process to exit */
#define TRACE_ZOMBIE	0x10000	/* waiting for tracer to issue WAIT4 call */
#define DELAY_CALL	0x20000	/* waiting for call before sending signal */
#define TAINTED		0x40000 /* process is 'tainted' */
#define EVENT_CALL	0x80000	/* waiting for process event subscriber */
#define THREAD		0x100000 /* not the leader of its process */
#define GROUP_EXIT	0x200000 /* leader: process exits after its threads */
#define GROUP_CORE	0x400000 /* leader: GROUP_EXIT with a core dump */
#define THREAD_WAIT	0x800000 /* leader: waits in PM_THREAD_EXIT */
#define THREAD_END	0x1000000 /* thread ends after its VFS call */
#define PARKED		0x2000000 /* waits in PM_THREAD_PARK */
#define UNPARKED	0x4000000 /* next PM_THREAD_PARK returns at once */
#define SIGWAITING	0x8000000 /* waits in PM_SIGTIMEDWAIT */
#define WAKEUP		0x10000000 /* interrupt the call; see thread_wakeup */
#define JOB_STOPPED	0x20000000 /* leader: a stop signal stopped the process */
#define JOB_REPORT	0x40000000 /* leader: the parent did not see the stop */
#define EXEC_WAIT	0x80000000U /* leader: exec waits for the end of the threads */

/* Values of mp_vm_closing. */
#define VM_CLOSE_NONE	0	/* nothing waits */
#define VM_CLOSE_WAIT	1	/* PM waits for PM_VM_EXIT_DONE */
#define VM_CLOSE_DONE	2	/* PM_VM_EXIT_DONE came before the reply */

/* Tell if a different service works for slot 'rmp'. PM must not end or exec the
 * slot, and must not make a signal frame for it. restart_sigs() does the work that
 * waited.
 */
#define call_pending(rmp) \
	(((rmp)->mp_flags & (VFS_CALL | EVENT_CALL)) || (rmp)->mp_busy)

/* The calls that wait in PM. A signal interrupts them with EINTR. */
#define PM_SUSPENDED	(WAITING | SIGSUSPENDED | THREAD_WAIT | PARKED | SIGWAITING)

#define MP_MAGIC	0xC0FFEE0
