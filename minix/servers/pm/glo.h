/* EXTERN should be extern except in table.c */
#ifdef _TABLE
#undef EXTERN
#define EXTERN
#endif

/* Global variables. */
EXTERN int procs_in_use;	/* how many processes are marked as IN_USE */
EXTERN char monitor_params[MULTIBOOT_PARAM_BUF_SIZE];

/* Misc.c */
extern struct utsname uts_val;	/* uname info */

/* The state of the call that PM handles. It belongs to the thread of PM that
 * handles the call (docs/pm-threads.md).
 */
struct pm_call {
  struct mproc *pc_mp;		/* ptr to 'mproc' slot of current process */
  message pc_m_in;		/* the incoming message itself is kept here. */
  int pc_who_p, pc_who_e;	/* caller's proc number, endpoint */
  int pc_call_nr;		/* system call number */
  struct mproc *pc_caller;	/* the slot whose PM call is in work, or NULL */
  int pc_frame;			/* the call made a signal frame in its caller */
};
EXTERN struct pm_call pm_calls[SRV_NR_SLOTS];

/* The PM lock protects all state of PM. */
EXTERN struct srv_lock pm_lock;

static inline struct pm_call *pm_call_cur(void)
{
/* The state of the call of the current thread. */
  return &pm_calls[srv_thread_self()];
}

#define mp		(pm_call_cur()->pc_mp)
#define m_in		(pm_call_cur()->pc_m_in)
#define who_p		(pm_call_cur()->pc_who_p)
#define who_e		(pm_call_cur()->pc_who_e)
#define call_nr		(pm_call_cur()->pc_call_nr)
#define call_slot	(pm_call_cur()->pc_caller)
#define call_frame	(pm_call_cur()->pc_frame)

extern int (* const call_vec[])(void);
EXTERN sigset_t core_sset;	/* which signals cause core images */
EXTERN sigset_t ign_sset;	/* which signals are by default ignored */
EXTERN sigset_t noign_sset;	/* which signals cannot be ignored */

EXTERN u32_t system_hz;		/* System clock frequency. */
EXTERN int abort_flag;

EXTERN struct machine machine;		/* machine info */
#ifdef CONFIG_SMP
EXTERN int cpu_proc[CONFIG_MAX_CPUS];
#endif
