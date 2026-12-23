/* This file contains the scheduling policy for SCHED
 *
 * The entry points are:
 *   do_noquantum:        Called on behalf of process' that run out of quantum
 *   do_start_scheduling  Request to start scheduling a proc
 *   do_stop_scheduling   Request to stop scheduling a proc
 *   do_nice		  Request to change the nice level on a proc
 *   init_scheduling      Called from main.c to set up/prepare scheduling
 */
#include "sched.h"
#include "schedproc.h"
#include <assert.h>
#include <minix/com.h>
#include <machine/archtypes.h>
#include <string.h>

static unsigned balance_timeout;

/*
 * How often to balance the queues, in seconds. A process that the scheduler
 * moved below other runnable processes can wait this long for each step
 * back up (see balance_queues()), as with the schedcpu() period of 4BSD.
 */
#define BALANCE_TIMEOUT	1

static int schedule_process(struct schedproc * rmp, unsigned flags);

#define SCHEDULE_CHANGE_PRIO	0x1
#define SCHEDULE_CHANGE_QUANTUM	0x2
#define SCHEDULE_CHANGE_CPU	0x4

#define SCHEDULE_CHANGE_ALL	(	\
		SCHEDULE_CHANGE_PRIO	|	\
		SCHEDULE_CHANGE_QUANTUM	|	\
		SCHEDULE_CHANGE_CPU		\
		)

#define schedule_process_local(p)	\
	schedule_process(p, SCHEDULE_CHANGE_PRIO | SCHEDULE_CHANGE_QUANTUM)
#define schedule_process_migrate(p)	\
	schedule_process(p, SCHEDULE_CHANGE_CPU)

#define CPU_DEAD	-1

#define cpu_is_available(c)	(cpu_proc[c] >= 0)

#define DEFAULT_USER_TIME_SLICE 200

/* processes created by RS are sysytem processes */
#define is_system_proc(p)	((p)->parent == RS_PROC_NR)

/*
 * The number of user processes on each CPU, or CPU_DEAD. pick_cpu() counts
 * each user process once, when its scheduling starts, and
 * do_stop_scheduling() subtracts it from the same CPU. The system processes
 * are on the boot CPU, and are not in the count: they are idle most of the
 * time.
 */
static int cpu_proc[CONFIG_MAX_CPUS];

#ifdef CONFIG_SMP
/*
 * Count the threads of the same service on each CPU, if proc is a thread of a
 * service: its parent is the service, not RS.
 */
static void count_threads(const struct schedproc * proc, int * count)
{
	const struct schedproc *rmp;
	int parent_nr;

	memset(count, 0, CONFIG_MAX_CPUS * sizeof(count[0]));
	if (sched_isokendpt(proc->parent, &parent_nr) != OK ||
	    !is_system_proc(&schedproc[parent_nr]))
		return;
	for (rmp = schedproc; rmp < &schedproc[NR_PROCS]; rmp++)
		if ((rmp->flags & IN_USE) && rmp != proc &&
		    rmp->parent == proc->parent)
			count[rmp->cpu]++;
}
#endif

static void pick_cpu(struct schedproc * proc, int want)
{
#ifdef CONFIG_SMP
	unsigned cpu, c;
	int threads[CONFIG_MAX_CPUS];

	/* Schedule a system process on the CPU of its service configuration
	 * (WANT), or else on the boot CPU. Put a user process on the CPU
	 * with the fewest user processes. Each thread of a service gets a CPU
	 * of its own while there are such CPUs: a client then has a thread on
	 * its CPU, which does its requests there.
	 */
	if (is_system_proc(proc)) {
		if (want >= 0 && (unsigned)want < machine.processors_count &&
		    cpu_is_available(want))
			proc->cpu = want;
		else
			proc->cpu = machine.bsp_id;
		return;
	}
	count_threads(proc, threads);
	cpu = machine.bsp_id;
	for (c = 0; c < machine.processors_count; c++) {
		if (!cpu_is_available(c))
			continue;
		if (!cpu_is_available(cpu) || threads[c] < threads[cpu] ||
		    (threads[c] == threads[cpu] && cpu_proc[c] < cpu_proc[cpu]))
			cpu = c;
	}
	proc->cpu = cpu;
	cpu_proc[cpu]++;
#else
	proc->cpu = 0;
#endif
}

/*===========================================================================*
 *				do_noquantum				     *
 *===========================================================================*/

int do_noquantum(message *m_ptr)
{
	register struct schedproc *rmp;
	int rv, proc_nr_n;

	if (sched_isokendpt(m_ptr->m_source, &proc_nr_n) != OK) {
		printf("SCHED: WARNING: got an invalid endpoint in OOQ msg %u.\n",
		m_ptr->m_source);
		return EBADEPT;
	}

	rmp = &schedproc[proc_nr_n];
	rmp->quanta++;
	if (rmp->priority < MIN_USER_Q) {
		rmp->priority += 1; /* lower priority */
	}

	if ((rv = schedule_process_local(rmp)) != OK) {
		return rv;
	}
	return OK;
}

/*===========================================================================*
 *				do_stop_scheduling			     *
 *===========================================================================*/
int do_stop_scheduling(message *m_ptr)
{
	register struct schedproc *rmp;
	int proc_nr_n;

	/* check who can send you requests */
	if (!accept_message(m_ptr))
		return EPERM;

	if (sched_isokendpt(m_ptr->m_lsys_sched_scheduling_stop.endpoint,
		    &proc_nr_n) != OK) {
		printf("SCHED: WARNING: got an invalid endpoint in OOQ msg "
		"%d\n", m_ptr->m_lsys_sched_scheduling_stop.endpoint);
		return EBADEPT;
	}

	rmp = &schedproc[proc_nr_n];
#ifdef CONFIG_SMP
	if (!is_system_proc(rmp) && cpu_is_available(rmp->cpu))
		cpu_proc[rmp->cpu]--;
#endif
	rmp->flags = 0; /*&= ~IN_USE;*/

	return OK;
}

/*===========================================================================*
 *				do_start_scheduling			     *
 *===========================================================================*/
int do_start_scheduling(message *m_ptr)
{
	register struct schedproc *rmp;
	int rv, proc_nr_n, parent_nr_n, want;
	
	/* we can handle two kinds of messages here */
	assert(m_ptr->m_type == SCHEDULING_START || 
		m_ptr->m_type == SCHEDULING_INHERIT);

	/* check who can send you requests */
	if (!accept_message(m_ptr))
		return EPERM;

	/* Resolve endpoint to proc slot. */
	if ((rv = sched_isemtyendpt(m_ptr->m_lsys_sched_scheduling_start.endpoint,
			&proc_nr_n)) != OK) {
		return rv;
	}
	rmp = &schedproc[proc_nr_n];

	/* Populate process slot */
	rmp->endpoint     = m_ptr->m_lsys_sched_scheduling_start.endpoint;
	rmp->parent       = m_ptr->m_lsys_sched_scheduling_start.parent;
	rmp->quanta       = 0;
	rmp->max_priority = m_ptr->m_lsys_sched_scheduling_start.maxprio;
	if (rmp->max_priority >= NR_SCHED_QUEUES) {
		return EINVAL;
	}

	/* Inherit current priority and time slice from parent. Since there
	 * is currently only one scheduler scheduling the whole system, this
	 * value is local and we assert that the parent endpoint is valid */
	if (rmp->endpoint == rmp->parent) {
		/* We have a special case here for init, which is the first
		   process scheduled, and the parent of itself. */
		rmp->priority   = USER_Q;
		rmp->time_slice = DEFAULT_USER_TIME_SLICE;

		/*
		 * Since kernel never changes the cpu of a process, all are
		 * started on the BSP and the userspace scheduling hasn't
		 * changed that yet either, we can be sure that BSP is the
		 * processor where the processes run now.
		 */
#ifdef CONFIG_SMP
		rmp->cpu = machine.bsp_id;
		/* FIXME set the cpu mask */
#endif
	}
	
	switch (m_ptr->m_type) {

	case SCHEDULING_START:
		/* We have a special case here for system processes, for which
		 * quanum and priority are set explicitly rather than inherited 
		 * from the parent */
		rmp->priority   = rmp->max_priority;
		rmp->time_slice = m_ptr->m_lsys_sched_scheduling_start.quantum;
		break;
		
	case SCHEDULING_INHERIT:
		/* Inherit current priority and time slice from parent. Since there
		 * is currently only one scheduler scheduling the whole system, this
		 * value is local and we assert that the parent endpoint is valid */
		if ((rv = sched_isokendpt(m_ptr->m_lsys_sched_scheduling_start.parent,
				&parent_nr_n)) != OK)
			return rv;

		rmp->priority = schedproc[parent_nr_n].priority;
		rmp->time_slice = schedproc[parent_nr_n].time_slice;

		/* A child never gets a higher maximum priority than its
		 * parent. PM gives 0 for a thread of a system service: the
		 * thread gets the maximum priority of the service.
		 */
		if (rmp->max_priority < schedproc[parent_nr_n].max_priority)
			rmp->max_priority =
			    schedproc[parent_nr_n].max_priority;
		break;
		
	default: 
		/* not reachable */
		assert(0);
	}

	/* Take over scheduling the process. The kernel reply message populates
	 * the processes current priority and its time slice */
	if ((rv = sys_schedctl(0, rmp->endpoint, 0, 0, 0)) != OK) {
		printf("Sched: Error taking over scheduling for %d, kernel said %d\n",
			rmp->endpoint, rv);
		return rv;
	}
	rmp->flags = IN_USE;

	/* Schedule the process, giving it some quantum. Only RS gives a CPU
	 * (SCHEDULING_START), from the configuration of a service.
	 */
	want = (m_ptr->m_type == SCHEDULING_START) ?
	    m_ptr->m_lsys_sched_scheduling_start.cpu : USER_DEFAULT_CPU;
	pick_cpu(rmp, want);
	while ((rv = schedule_process(rmp, SCHEDULE_CHANGE_ALL)) == EBADCPU) {
		/* don't try this CPU ever again */
		cpu_proc[rmp->cpu] = CPU_DEAD;
		pick_cpu(rmp, USER_DEFAULT_CPU);
	}

	if (rv != OK) {
		printf("Sched: Error while scheduling process, kernel replied %d\n",
			rv);
		return rv;
	}

	/* Mark ourselves as the new scheduler.
	 * By default, processes are scheduled by the parents scheduler. In case
	 * this scheduler would want to delegate scheduling to another
	 * scheduler, it could do so and then write the endpoint of that
	 * scheduler into the "scheduler" field.
	 */

	m_ptr->m_sched_lsys_scheduling_start.scheduler = SCHED_PROC_NR;

	return OK;
}

/*===========================================================================*
 *				do_nice					     *
 *===========================================================================*/
int do_nice(message *m_ptr)
{
	struct schedproc *rmp;
	int rv;
	int proc_nr_n;
	unsigned new_q, old_q, old_max_q;

	/* check who can send you requests */
	if (!accept_message(m_ptr))
		return EPERM;

	if (sched_isokendpt(m_ptr->m_pm_sched_scheduling_set_nice.endpoint, &proc_nr_n) != OK) {
		printf("SCHED: WARNING: got an invalid endpoint in OoQ msg "
		"%d\n", m_ptr->m_pm_sched_scheduling_set_nice.endpoint);
		return EBADEPT;
	}

	rmp = &schedproc[proc_nr_n];
	new_q = m_ptr->m_pm_sched_scheduling_set_nice.maxprio;
	if (new_q >= NR_SCHED_QUEUES) {
		return EINVAL;
	}

	/* Store old values, in case we need to roll back the changes */
	old_q     = rmp->priority;
	old_max_q = rmp->max_priority;

	/* Update the proc entry and reschedule the process */
	rmp->max_priority = rmp->priority = new_q;

	if ((rv = schedule_process_local(rmp)) != OK) {
		/* Something went wrong when rescheduling the process, roll
		 * back the changes to proc struct */
		rmp->priority     = old_q;
		rmp->max_priority = old_max_q;
	}

	return rv;
}

/*===========================================================================*
 *				schedule_process			     *
 *===========================================================================*/
static int schedule_process(struct schedproc * rmp, unsigned flags)
{
	int err;
	int new_prio, new_quantum, new_cpu, niced;

	if (flags & SCHEDULE_CHANGE_PRIO)
		new_prio = rmp->priority;
	else
		new_prio = -1;

	if (flags & SCHEDULE_CHANGE_QUANTUM)
		new_quantum = rmp->time_slice;
	else
		new_quantum = -1;

	if (flags & SCHEDULE_CHANGE_CPU)
		new_cpu = rmp->cpu;
	else
		new_cpu = -1;

	niced = (rmp->max_priority > USER_Q);

	if ((err = sys_schedule(rmp->endpoint, new_prio,
		new_quantum, new_cpu, niced)) != OK) {
		printf("PM: An error occurred when trying to schedule %d: %d\n",
		rmp->endpoint, err);
	}

	return err;
}


/*===========================================================================*
 *				init_scheduling				     *
 *===========================================================================*/
void init_scheduling(void)
{
	int r;

	balance_timeout = BALANCE_TIMEOUT * sys_hz();

	if ((r = sys_setalarm(balance_timeout, 0)) != OK)
		panic("sys_setalarm failed: %d", r);
}

#ifdef CONFIG_SMP
/*
 * The number of busy user processes on each CPU. A busy process used at
 * least one full quantum since the last balance. Processes that sleep do
 * not count: a CPU that has only sleeping processes is idle.
 */
static int cpu_busy[CONFIG_MAX_CPUS];
#endif

static void count_busy(void)
{
#ifdef CONFIG_SMP
	struct schedproc *rmp;
	int proc_nr;

	memset(cpu_busy, 0, sizeof(cpu_busy));
	for (proc_nr=0, rmp=schedproc; proc_nr < NR_PROCS; proc_nr++, rmp++) {
		if ((rmp->flags & IN_USE) && rmp->quanta > 0 &&
		    !is_system_proc(rmp))
			cpu_busy[rmp->cpu]++;
	}
#endif
}

/*
 * Move a busy user process to a CPU with at least two busy processes fewer,
 * if there is one. The kernel does not move processes between CPUs by
 * itself, and pick_cpu() selects a CPU only when a process starts. Without
 * this, two busy processes can share one CPU while another CPU is idle.
 * Return 1 if the CPU of the process changed.
 */
static int move_cpu(struct schedproc * proc)
{
#ifdef CONFIG_SMP
	unsigned c, cpu;
	int load;

	if (proc->quanta == 0 || is_system_proc(proc) ||
	    !cpu_is_available(proc->cpu))
		return 0;
	cpu = proc->cpu;
	load = cpu_busy[cpu] - 1;	/* the load after a move */
	for (c = 0; c < machine.processors_count; c++) {
		if (cpu_is_available(c) && cpu_busy[c] < load) {
			load = cpu_busy[c];
			cpu = c;
		}
	}
	if (cpu == proc->cpu)
		return 0;
	cpu_busy[proc->cpu]--;
	cpu_busy[cpu]++;
	cpu_proc[proc->cpu]--;
	cpu_proc[cpu]++;
	proc->cpu = cpu;
	return 1;
#else
	return 0;
#endif
}

/*===========================================================================*
 *				balance_queues				     *
 *===========================================================================*/

/*
 * Raise each process that is below its maximum priority by one step. The
 * scheduler lowers a process by one step each time that it uses a full
 * quantum (do_noquantum()). A process that makes many system calls uses
 * little of its own quantum, because the servers do its work, and it keeps
 * its priority. A process below such processes runs only after this
 * function raised it to their priority.
 */
void balance_queues(void)
{
	struct schedproc *rmp;
	int r, proc_nr, raise, move;

	count_busy();
	for (proc_nr=0, rmp=schedproc; proc_nr < NR_PROCS; proc_nr++, rmp++) {
		if (!(rmp->flags & IN_USE))
			continue;
		raise = rmp->priority > rmp->max_priority;
		move = move_cpu(rmp);
		rmp->quanta = 0;
		if (raise)
			rmp->priority -= 1;
		if (move)
			schedule_process(rmp, SCHEDULE_CHANGE_ALL);
		else if (raise)
			schedule_process_local(rmp);
	}

	if ((r = sys_setalarm(balance_timeout, 0)) != OK)
		panic("sys_setalarm failed: %d", r);
}
