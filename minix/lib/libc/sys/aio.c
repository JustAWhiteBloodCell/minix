#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <sys/aio.h>
#include <sys/lock.h>
#include <sys/lwp.h>
#include <sys/mman.h>
#include <sys/queue.h>
#include <sys/time.h>
#include <sys/tls.h>

#include <aio.h>
#include <errno.h>
#include <fcntl.h>
#include <lwp.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

/*
 * POSIX asynchronous I/O. As in the NetBSD kernel, worker threads of the
 * process do the jobs; here they are threads of libc. A job goes into a
 * queue, and an idle worker takes it. When all workers are busy, a new
 * worker starts, up to AIO_WORKERS_MAX: a job that waits, for example a
 * read from an empty pipe, then does not stop the other jobs.
 *
 * The workers do not use errno, malloc or other state of libc: a program
 * without libpthread has one errno for all threads. They also do not use
 * functions that libpthread replaces: they have no pthread structure. They
 * send the calls to VFS and PM themselves, and use the lock of this file only.
 *
 * aio_suspend(2) parks the thread in PM. A worker that ends a job unparks
 * the threads that wait. aio_suspend is a cancellation point: libpthread
 * supplies __aio_suspend50, which calls _sys___aio_suspend50.
 */

#define AIO_JOBS		256	/* most jobs in the queue or busy */
#define AIO_LIOS		32	/* most lio_listio(3) calls busy */
#define AIO_WAITERS		64	/* most threads in aio_suspend(2) */
#define AIO_WORKERS_MAX		8
#define AIO_STACK_SIZE		(64 * 1024)

/* The _state of an aiocb. */
#define JOB_NONE	0	/* not submitted, or aio_return(3) done */
#define JOB_WIP		1	/* in the queue or busy */
#define JOB_DONE	2	/* _errno and _retval are set */

/* The operation of a job. */
#define OP_READ		1
#define OP_WRITE	2
#define OP_FSYNC	3
#define OP_DSYNC	4

struct aio_lio {
	int in_use;
	int pending;		/* jobs that are not done */
	int errors;		/* jobs that ended with an error */
	int wait;		/* LIO_WAIT: the caller frees the group */
	lwpid_t waiter;		/* LIO_WAIT: the caller */
	int signo;		/* LIO_NOWAIT: signal at the end, or 0 */
};

struct aio_job {
	struct aiocb *cb;
	int op;
	int busy;		/* a worker does the job */
	struct aio_lio *lio;
	TAILQ_ENTRY(aio_job) next;
};

static __cpu_simple_lock_t aio_lock = __SIMPLELOCK_UNLOCKED;
static struct aio_job jobs[AIO_JOBS];
static struct aio_lio lios[AIO_LIOS];
static TAILQ_HEAD(, aio_job) queue = TAILQ_HEAD_INITIALIZER(queue);
static TAILQ_HEAD(, aio_job) busy = TAILQ_HEAD_INITIALIZER(busy);
static TAILQ_HEAD(, aio_job) free_jobs = TAILQ_HEAD_INITIALIZER(free_jobs);
static lwpid_t waiters[AIO_WAITERS];
static lwpid_t idle[AIO_WORKERS_MAX];
static int nidle, nworkers, initialized;
static pid_t aio_pid;

int _sys___aio_suspend50(const struct aiocb * const [], int,
	const struct timespec *);

#ifdef __weak_alias
__weak_alias(__aio_suspend50, _sys___aio_suspend50)
#endif

/* Send a call; give the result, or a negative error code. No errno. */
static int
raw_call(endpoint_t who, int type, message *m)
{
	int r;

	m->m_type = type;
	if ((r = ipc_sendrec(who, m)) != 0)
		return r < 0 ? r : -r;
	return m->m_type;
}

/*
 * Let other threads run. sched_yield(3) is a function of libpthread in a
 * program that uses libpthread, and it writes to the pthread structure of the
 * thread. A worker has no such structure.
 */
static void
raw_yield(void)
{
	message m;

	memset(&m, 0, sizeof(m));
	(void)raw_call(PM_PROC_NR, PM_SCHED_YIELD, &m);
}

static void
lock(void)
{

	while (!__cpu_simple_lock_try(&aio_lock))
		raw_yield();
}

static void
unlock(void)
{

	__cpu_simple_unlock(&aio_lock);
}

/*
 * Park and unpark with no errno, as _lwp_park(2) and _lwp_unpark(2) do: in
 * the kernel if it has the calls, else in PM. The two must use the same
 * place, because an unpark in PM does not end a park in the kernel.
 */
static void
raw_unpark(lwpid_t lwp)
{
	message m;

	if (_minix_ipcvecs.unpark != NULL) {
		(void)_ipc_unpark(lwp, NULL);
		return;
	}
	memset(&m, 0, sizeof(m));
	m.m_lc_pm_lwp.lwp = lwp;
	(void)raw_call(PM_PROC_NR, PM_THREAD_UNPARK, &m);
}

static void
raw_park(void)
{
	message m;

	if (_minix_ipcvecs.park != NULL) {
		(void)_ipc_park(NONE, NULL);
		return;
	}
	memset(&m, 0, sizeof(m));
	(void)raw_call(PM_PROC_NR, PM_THREAD_PARK, &m);
}

static void
raw_signal(int signo)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_sig.pid = aio_pid;
	m.m_lc_pm_sig.nr = signo;
	(void)raw_call(PM_PROC_NR, PM_KILL, &m);
}

/* A read or write at the offset of the job; the offset does not apply to a
 * pipe or a socket.
 */
static ssize_t
raw_rw(int type, struct aiocb *cb)
{
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_readwrite.fd = cb->aio_fildes;
	m.m_lc_vfs_readwrite.buf = (vir_bytes)cb->aio_buf;
	m.m_lc_vfs_readwrite.len = cb->aio_nbytes;
	m.m_lc_vfs_readwrite.pos = cb->aio_offset;
	m.m_lc_vfs_readwrite.flags = VFS_RW_POS;
	r = raw_call(VFS_PROC_NR, type, &m);
	if (r != -ESPIPE)
		return r;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_readwrite.fd = cb->aio_fildes;
	m.m_lc_vfs_readwrite.buf = (vir_bytes)cb->aio_buf;
	m.m_lc_vfs_readwrite.len = cb->aio_nbytes;
	return raw_call(VFS_PROC_NR, type, &m);
}

static ssize_t
do_job(struct aio_job *job)
{
	message m;

	switch (job->op) {
	case OP_READ:
		return raw_rw(VFS_READ, job->cb);
	case OP_WRITE:
		return raw_rw(VFS_WRITE, job->cb);
	default:
		/* The file systems write all data and metadata on VFS_FSYNC,
		 * also for O_DSYNC.
		 */
		memset(&m, 0, sizeof(m));
		m.m_lc_vfs_fsync.fd = job->cb->aio_fildes;
		return raw_call(VFS_PROC_NR, VFS_FSYNC, &m);
	}
}

/*
 * Set the result of 'job' and give the signal to send, or 0. If the job ends
 * a lio_listio(3) call with LIO_WAIT, set '*lio_waiter' to the caller of
 * that call. The caller holds the lock.
 */
static int
job_end(struct aio_job *job, ssize_t r, lwpid_t *lio_waiter)
{
	struct aiocb *cb = job->cb;
	struct aio_lio *lio;
	int signo;

	cb->_retval = r < 0 ? -1 : r;
	cb->_errno = r < 0 ? (int)-r : 0;
	__insn_barrier();
	cb->_state = JOB_DONE;

	signo = 0;
	if (cb->aio_sigevent.sigev_notify == SIGEV_SIGNAL)
		signo = cb->aio_sigevent.sigev_signo;

	if ((lio = job->lio) != NULL) {
		if (r < 0)
			lio->errors++;
		if (--lio->pending == 0) {
			if (lio->wait)
				*lio_waiter = lio->waiter;
			else {
				if (signo == 0)
					signo = lio->signo;
				lio->in_use = 0;
			}
		}
	}

	job->cb = NULL;
	TAILQ_INSERT_TAIL(&free_jobs, job, next);
	return signo;
}

/* Collect the threads in aio_suspend(2). The caller holds the lock. */
static int
collect_waiters(lwpid_t *unpark)
{
	int i, n;

	for (i = n = 0; i < AIO_WAITERS; i++)
		if (waiters[i] != 0)
			unpark[n++] = waiters[i];
	return n;
}

static void
worker(void *arg)
{
	lwpid_t unpark[AIO_WAITERS + 1];
	struct aio_job *job;
	lwpid_t self, lio_waiter;
	int i, nunpark, signo;
	ssize_t r;

	(void)arg;
	self = _lwp_self();
	for (;;) {
		lock();
		if ((job = TAILQ_FIRST(&queue)) == NULL) {
			idle[nidle++] = self;
			unlock();
			raw_park();
			continue;
		}
		TAILQ_REMOVE(&queue, job, next);
		job->busy = 1;
		TAILQ_INSERT_TAIL(&busy, job, next);
		unlock();

		r = do_job(job);

		lock();
		TAILQ_REMOVE(&busy, job, next);
		job->busy = 0;
		lio_waiter = 0;
		signo = job_end(job, r, &lio_waiter);
		nunpark = collect_waiters(unpark);
		if (lio_waiter != 0)
			unpark[nunpark++] = lio_waiter;
		unlock();

		for (i = 0; i < nunpark; i++)
			raw_unpark(unpark[i]);
		if (signo != 0)
			raw_signal(signo);
	}
}

/* Start a worker. The caller does not hold the lock. */
static int
start_worker(void)
{
	sigset_t all, old;
	struct tls_tcb *tcb;
	ucontext_t uc;
	lwpid_t lid;
	void *stack;
	int r;

	stack = mmap(NULL, AIO_STACK_SIZE, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE, -1, 0);
	if (stack == MAP_FAILED)
		return -1;
	if ((tcb = _rtld_tls_allocate()) == NULL) {
		munmap(stack, AIO_STACK_SIZE);
		return -1;
	}

	/* A worker blocks all signals: they are for the other threads. */
	sigfillset(&all);
	sigprocmask(SIG_SETMASK, &all, &old);
	_lwp_makecontext(&uc, worker, NULL, tcb, stack, AIO_STACK_SIZE);
	r = _lwp_create(&uc, 0, &lid);
	sigprocmask(SIG_SETMASK, &old, NULL);
	if (r != 0) {
		_rtld_tls_free(tcb);
		munmap(stack, AIO_STACK_SIZE);
		return -1;
	}
	return 0;
}

static void
aio_prepare(void)
{

	lock();
}

static void
aio_parent(void)
{

	unlock();
}

/* POSIX: the child of fork(2) has no jobs. */
static void
aio_child(void)
{
	int i;

	TAILQ_INIT(&queue);
	TAILQ_INIT(&busy);
	TAILQ_INIT(&free_jobs);
	for (i = 0; i < AIO_JOBS; i++) {
		jobs[i].cb = NULL;
		TAILQ_INSERT_TAIL(&free_jobs, &jobs[i], next);
	}
	memset(lios, 0, sizeof(lios));
	memset(waiters, 0, sizeof(waiters));
	nidle = nworkers = 0;
	aio_pid = getpid();
	unlock();
}

static void
aio_init(void)
{
	int i;

	lock();
	if (initialized) {
		unlock();
		return;
	}
	for (i = 0; i < AIO_JOBS; i++)
		TAILQ_INSERT_TAIL(&free_jobs, &jobs[i], next);
	aio_pid = getpid();
	initialized = 1;
	unlock();
	pthread_atfork(aio_prepare, aio_parent, aio_child);
}

static int
check_sigevent(const struct sigevent *sev)
{

	switch (sev->sigev_notify) {
	case SIGEV_NONE:
		return 0;
	case SIGEV_SIGNAL:
		if (sev->sigev_signo > 0 && sev->sigev_signo < _NSIG)
			return 0;
		break;
	}
	/* SIGEV_THREAD needs libpthread; the NetBSD kernel also does not
	 * have it for AIO.
	 */
	errno = EINVAL;
	return -1;
}

/* Check the request; the caller holds the lock. Return a free job. */
static struct aio_job *
job_get(struct aiocb *cb, int op)
{
	struct aio_job *job;

	if (cb->_state == JOB_WIP) {
		errno = EINVAL;
		return NULL;
	}
	if ((job = TAILQ_FIRST(&free_jobs)) == NULL) {
		errno = EAGAIN;
		return NULL;
	}
	TAILQ_REMOVE(&free_jobs, job, next);
	job->cb = cb;
	job->op = op;
	job->busy = 0;
	job->lio = NULL;
	cb->_state = JOB_WIP;
	cb->_errno = EINPROGRESS;
	cb->_retval = -1;
	return job;
}

/* Let a worker take the jobs. The caller does not hold the lock. */
static void
wake_worker(void)
{
	lwpid_t lid;
	int start;

	lock();
	lid = 0;
	start = 0;
	if (nidle > 0)
		lid = idle[--nidle];
	else if (nworkers < AIO_WORKERS_MAX) {
		nworkers++;
		start = 1;
	}
	unlock();

	if (lid != 0)
		raw_unpark(lid);
	else if (start && start_worker() != 0) {
		lock();
		nworkers--;
		unlock();
	}
}

static int
check_request(struct aiocb *cb, int op)
{
	int flags;

	if ((flags = fcntl(cb->aio_fildes, F_GETFL)) < 0)
		return -1;	/* EBADF */
	if ((op == OP_READ && (flags & O_ACCMODE) == O_WRONLY) ||
	    (op == OP_WRITE && (flags & O_ACCMODE) == O_RDONLY)) {
		errno = EBADF;
		return -1;
	}
	if ((op == OP_READ || op == OP_WRITE) && cb->aio_offset < 0) {
		errno = EINVAL;
		return -1;
	}
	return check_sigevent(&cb->aio_sigevent);
}

static int
submit(struct aiocb *cb, int op)
{
	struct aio_job *job;

	if (!initialized)
		aio_init();
	if (check_request(cb, op) != 0)
		return -1;
	lock();
	if ((job = job_get(cb, op)) == NULL) {
		unlock();
		return -1;
	}
	TAILQ_INSERT_TAIL(&queue, job, next);
	unlock();
	wake_worker();
	return 0;
}

int
aio_read(struct aiocb *cb)
{

	return submit(cb, OP_READ);
}

int
aio_write(struct aiocb *cb)
{

	return submit(cb, OP_WRITE);
}

int
aio_fsync(int op, struct aiocb *cb)
{

	if (op != O_SYNC && op != O_DSYNC) {
		errno = EINVAL;
		return -1;
	}
	return submit(cb, op == O_SYNC ? OP_FSYNC : OP_DSYNC);
}

int
aio_error(const struct aiocb *cb)
{

	switch (cb->_state) {
	case JOB_WIP:
		return EINPROGRESS;
	case JOB_DONE:
		__insn_barrier();
		return cb->_errno;
	}
	errno = EINVAL;
	return -1;
}

ssize_t
aio_return(struct aiocb *cb)
{
	ssize_t r;

	if (cb->_state != JOB_DONE) {
		errno = EINVAL;
		return -1;
	}
	__insn_barrier();
	r = cb->_retval;
	if (r < 0)
		errno = cb->_errno;
	cb->_state = JOB_NONE;
	return r;
}

int
aio_cancel(int fd, struct aiocb *cb)
{
	lwpid_t unpark[AIO_WAITERS + AIO_LIOS];
	struct aio_job *job, *next;
	lwpid_t lio_waiter;
	int i, nunpark, canceled, notcanceled, signo[AIO_JOBS], nsig;

	if (fcntl(fd, F_GETFD) < 0)
		return -1;	/* EBADF */
	if (cb != NULL && cb->aio_fildes != fd) {
		errno = EINVAL;
		return -1;
	}
	if (!initialized)
		return AIO_ALLDONE;

	canceled = notcanceled = nunpark = nsig = 0;
	lock();
	for (job = TAILQ_FIRST(&queue); job != NULL; job = next) {
		next = TAILQ_NEXT(job, next);
		if (job->cb->aio_fildes != fd || (cb != NULL && job->cb != cb))
			continue;
		TAILQ_REMOVE(&queue, job, next);
		lio_waiter = 0;
		signo[nsig] = job_end(job, -ECANCELED, &lio_waiter);
		if (signo[nsig] != 0)
			nsig++;
		if (lio_waiter != 0)
			unpark[nunpark++] = lio_waiter;
		canceled++;
	}
	if (canceled > 0)
		nunpark += collect_waiters(&unpark[nunpark]);
	TAILQ_FOREACH(job, &busy, next) {
		if (job->cb->aio_fildes == fd && (cb == NULL || job->cb == cb))
			notcanceled++;
	}
	unlock();

	for (i = 0; i < nunpark; i++)
		raw_unpark(unpark[i]);
	for (i = 0; i < nsig; i++)
		raw_signal(signo[i]);

	if (notcanceled > 0)
		return AIO_NOTCANCELED;
	return canceled > 0 ? AIO_CANCELED : AIO_ALLDONE;
}

/* Wait until a job of 'list' is done, the time 'abst' comes, or a signal or
 * a wake-up comes.
 */
int
_sys___aio_suspend50(const struct aiocb * const list[], int nent,
	const struct timespec *timeout)
{
	struct timespec abst, now;
	lwpid_t self;
	int i, slot, r;

	if (nent <= 0) {
		errno = EINVAL;
		return -1;
	}
	if (timeout != NULL) {
		if (timeout->tv_sec < 0 || timeout->tv_nsec < 0 ||
		    timeout->tv_nsec >= 1000000000L) {
			errno = EINVAL;
			return -1;
		}
		clock_gettime(CLOCK_MONOTONIC, &now);
		timespecadd(&now, timeout, &abst);
	}

	self = _lwp_self();
	slot = -1;
	r = 0;
	for (;;) {
		lock();
		for (i = 0; i < nent; i++)
			if (list[i] != NULL && list[i]->_state == JOB_DONE)
				break;
		if (i < nent) {
			if (slot >= 0)
				waiters[slot] = 0;
			unlock();
			return 0;
		}
		if (slot < 0) {
			for (slot = 0; slot < AIO_WAITERS; slot++)
				if (waiters[slot] == 0)
					break;
			if (slot == AIO_WAITERS) {
				unlock();
				errno = EAGAIN;
				return -1;
			}
			waiters[slot] = self;
		}
		unlock();

		if (r != 0)
			break;
		if (_lwp_park(CLOCK_MONOTONIC, TIMER_ABSTIME,
		    timeout != NULL ? &abst : NULL, 0, NULL, NULL) != 0) {
			if (errno == ETIMEDOUT)
				r = EAGAIN;
			else if (errno == EINTR)
				r = EINTR;
			/* EALREADY: an unpark came before the park. */
		}
	}

	/* Check the jobs a last time, then give the error. */
	lock();
	waiters[slot] = 0;
	unlock();
	errno = r;
	return -1;
}

int
lio_listio(int mode, struct aiocb * const * __restrict list, int nent,
	struct sigevent * __restrict sig)
{
	struct aio_job *job;
	struct aio_lio *lio;
	int i, n, op, err;

	if ((mode != LIO_WAIT && mode != LIO_NOWAIT) || nent <= 0 ||
	    nent > AIO_JOBS) {
		errno = EINVAL;
		return -1;
	}
	if (mode == LIO_NOWAIT && sig != NULL && check_sigevent(sig) != 0)
		return -1;
	if (!initialized)
		aio_init();

	for (i = 0; i < nent; i++) {
		if (list[i] == NULL || list[i]->aio_lio_opcode == LIO_NOP)
			continue;
		op = list[i]->aio_lio_opcode == LIO_READ ? OP_READ :
		    list[i]->aio_lio_opcode == LIO_WRITE ? OP_WRITE : 0;
		if (op == 0) {
			errno = EINVAL;
			return -1;
		}
		if (check_request(list[i], op) != 0)
			return -1;
	}

	lock();
	for (i = 0; i < AIO_LIOS; i++)
		if (!lios[i].in_use)
			break;
	if (i == AIO_LIOS) {
		unlock();
		errno = EAGAIN;
		return -1;
	}
	lio = &lios[i];
	memset(lio, 0, sizeof(*lio));
	lio->in_use = 1;
	lio->wait = mode == LIO_WAIT;
	lio->waiter = _lwp_self();
	if (mode == LIO_NOWAIT && sig != NULL &&
	    sig->sigev_notify == SIGEV_SIGNAL)
		lio->signo = sig->sigev_signo;

	/* Count the jobs first, so that no job ends the group early. */
	n = 0;
	for (i = 0; i < nent; i++)
		if (list[i] != NULL && list[i]->aio_lio_opcode != LIO_NOP)
			n++;
	lio->pending = n + 1;
	err = 0;
	for (i = 0; i < nent; i++) {
		if (list[i] == NULL || list[i]->aio_lio_opcode == LIO_NOP)
			continue;
		op = list[i]->aio_lio_opcode == LIO_READ ? OP_READ : OP_WRITE;
		if ((job = job_get(list[i], op)) == NULL) {
			/* POSIX: the jobs that did not start have EAGAIN. */
			list[i]->_state = JOB_DONE;
			list[i]->_errno = EAGAIN;
			list[i]->_retval = -1;
			lio->pending--;
			lio->errors++;
			err = EAGAIN;
			continue;
		}
		job->lio = lio;
		TAILQ_INSERT_TAIL(&queue, job, next);
	}
	lio->pending--;		/* the count of the caller */
	n = lio->pending;
	if (n == 0 && !lio->wait)
		lio->in_use = 0;
	unlock();

	for (i = 0; i < AIO_WORKERS_MAX && i < nent; i++)
		wake_worker();

	if (mode == LIO_NOWAIT) {
		if (n == 0 && lio->signo != 0)
			raw_signal(lio->signo);
		if (err != 0) {
			errno = err;
			return -1;
		}
		return 0;
	}

	/* LIO_WAIT: a signal does not end the wait of the jobs. */
	for (;;) {
		lock();
		n = lio->pending;
		unlock();
		if (n == 0)
			break;
		(void)_lwp_park(CLOCK_MONOTONIC, 0, NULL, 0, NULL, NULL);
	}
	lock();
	err = lio->errors;
	lio->in_use = 0;
	unlock();
	if (err != 0) {
		errno = EIO;
		return -1;
	}
	return 0;
}
