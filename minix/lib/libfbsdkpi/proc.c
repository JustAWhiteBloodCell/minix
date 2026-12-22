/*
 * The process and the threads of libfbsdkpi.
 *
 * All threads that run FreeBSD code are threads of one struct proc
 * (proc0), with the process ID of the process. The list p_threads of
 * proc0 has each struct thread; a struct thread stays in the list when its
 * POSIX thread ends (other threads can keep a pointer to it), with the
 * state TDS_INACTIVE. The list allproc has only proc0.
 *
 * proc0 has the system call vector of a 64-bit FreeBSD process: LinuxKPI
 * reads its ABI (SV_PROC_ABI()) for each ioctl. The thread has no system
 * call arguments (td_sa.code is 0), thus LinuxKPI gives the ioctl data to
 * the driver through its LINUX_IOCTL_MIN_PTR addresses.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/signalvar.h>
#include <sys/resourcevar.h>
#include <sys/sx.h>
#include <sys/sysent.h>

#include <vm/vm.h>
#include <vm/pmap.h>
#include <vm/vm_map.h>

#include "fbsdkpi_host.h"
#include "shim.h"

struct proc proc0;
struct proc *pageproc;		/* the shim has no page daemon */
/*
 * The address space of proc0 is empty: the memory of the process is not a
 * FreeBSD VM map, and vm_map_find() maps nothing in it.
 */
static struct vmspace proc0_vmspace;
static struct sysentvec proc0_sysent = {
	.sv_flags = SV_ABI_FREEBSD | SV_LP64,
};
struct proclist allproc = LIST_HEAD_INITIALIZER(allproc);
struct sx allproc_lock;
SX_SYSINIT(allproc_lock, &allproc_lock, "allproc");

/* LinuxKPI sets this function: it gives a thread its Linux task. */
int
linux_alloc_current_noop(struct thread *td __unused, int flags __unused)
{

	return (0);
}
int (*lkpi_alloc_current)(struct thread *, int) = linux_alloc_current_noop;

static volatile u_int next_tid = 100000;
static volatile u_int proc0_ready;

/* Make proc0 before the first thread uses it (the lock is static). */
static void
proc0_init(void)
{

	if (atomic_load_acq_int(&proc0_ready))
		return;
	critical_enter();
	if (!proc0_ready) {
		mtx_init(&proc0.p_mtx, "process lock", NULL,
		    MTX_DEF | MTX_DUPOK);
		TAILQ_INIT(&proc0.p_threads);
		proc0.p_pid = fbsdkpi_host_getpid();
		proc0.p_state = PRS_NORMAL;
		proc0.p_sysent = &proc0_sysent;
		proc0.p_vmspace = &proc0_vmspace;
		strlcpy(proc0.p_comm, "fbsdkpi", sizeof(proc0.p_comm));
		LIST_INSERT_HEAD(&allproc, &proc0, p_list);
		atomic_store_rel_int(&proc0_ready, 1);
	}
	critical_exit();
}

/* Give a new struct thread its ID and put it in proc0. */
void
fbsdkpi_thread_link(struct thread *td)
{

	proc0_init();
	td->td_proc = &proc0;
	/* libfbsdvfs sets them; they are NULL in the other programs. */
	td->td_ucred = proc0.p_ucred;
	td->td_limit = proc0.p_limit;
	td->td_tid = atomic_fetchadd_int(&next_tid, 1);
	/*
	 * No thread has the state TDS_RUNNING: the shim does not know if a
	 * thread of the process has a CPU. lockmgr(9) waits in a loop for an
	 * owner with this state. If the owner waited for that CPU or for a
	 * reply, the loop would run until the end of its quantum.
	 */
	TD_SET_STATE(td, TDS_CAN_RUN);
	mtx_lock(&proc0.p_mtx);
	TAILQ_INSERT_TAIL(&proc0.p_threads, td, td_plist);
	proc0.p_numthreads++;
	mtx_unlock(&proc0.p_mtx);
}

/* The POSIX thread of td ends. */
void
fbsdkpi_thread_unlink(struct thread *td)
{

	mtx_lock(&proc0.p_mtx);
	TD_SET_STATE(td, TDS_INACTIVE);
	proc0.p_numthreads--;
	mtx_unlock(&proc0.p_mtx);
}

/* pfind(9): the process, locked, or NULL. */
struct proc *
pfind(pid_t pid)
{

	proc0_init();
	if (pid != proc0.p_pid)
		return (NULL);
	PROC_LOCK(&proc0);
	return (&proc0);
}

struct proc *
pfind_any(pid_t pid)
{

	return (pfind(pid));
}

/* tdfind(9): the running thread tid of the process pid (-1: any), locked
 * with its process. */
struct thread *
tdfind(lwpid_t tid, pid_t pid)
{
	struct thread *td;

	proc0_init();
	if (pid != -1 && pid != proc0.p_pid)
		return (NULL);
	PROC_LOCK(&proc0);
	TAILQ_FOREACH(td, &proc0.p_threads, td_plist)
		if (td->td_tid == tid && TD_GET_STATE(td) != TDS_INACTIVE)
			return (td);
	PROC_UNLOCK(&proc0);
	return (NULL);
}

/* The threads of the shim do not get signals (see sleepq.c). */
void
tdsignal(struct thread *td __unused, int sig __unused)
{
}

/* The shim does not reap threads: a struct thread stays. */
void
thread_reap_barrier(void)
{
}

/* The resource limits: the shim sets no limit. */
rlim_t
lim_cur_proc(struct proc *p __unused, int which __unused)
{

	return (RLIM_INFINITY);
}
