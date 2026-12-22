/* Constants used by the Process Manager. */

#define NR_PIDS	       30000	/* process ids range from 0 to NR_PIDS-1.
				 * (magic constant: some old applications use
				 * a 'short' instead of pid_t.)
				 */

#define NO_PID	           0	/* pid value indicating no process */
#define INIT_PID	   1	/* INIT's process id number */

#define NO_TRACER	   0	/* process is not being traced */

#define NO_EVENTSUB	((char)-1) /* no current process event subscriber */

#define MAX_SECS	( (clock_t) (TMRDIFF_MAX/system_hz) )
				/* max.secs for setitimer() ((2^31-1)/HZ) */
#define NR_ITIMERS	   3	/* number of supported interval timers */

#define SEND_PRIORITY      1	/* send current priority queue to scheduler */
#define SEND_TIME_SLICE    2    /* send current time slice to scheduler */

/* The threads that receive calls, besides the leader (docs/pm-threads.md). Only
 * x86_64 has the kernel calls and the thread start that they need.
 */
#ifdef __x86_64__
#define PM_THREADS	   8
#else
#define PM_THREADS	   0
#endif

/* How PM does a call for a thread: see thread_call(). */
#define THREAD_CALL_SELF	0	/* for the thread itself */
#define THREAD_CALL_LEADER	1	/* for the leader of the process */
#define THREAD_CALL_NO		2	/* not for a thread */

/* The signals whose default action stops the process (job control). */
#define SIGS_IS_STOP(sig) \
	((sig) == SIGSTOP || (sig) == SIGTSTP || (sig) == SIGTTIN || \
	 (sig) == SIGTTOU)
