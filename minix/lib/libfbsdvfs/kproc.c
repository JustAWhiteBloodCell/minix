/*
 * libfbsdvfs: kproc(9). A kernel process is a thread of the process with a
 * struct proc of its own, for the states of kproc_suspend_check().
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/signalvar.h>
#include <sys/stdarg.h>

#include "vfsshim.h"

static MALLOC_DEFINE(M_KPROC, "kproc", "kernel processes");

struct kproc_arg {
	void	(*func)(void *);
	void	*arg;
	struct proc *p;
};

static void
kproc_main(void *arg)
{
	struct kproc_arg ka = *(struct kproc_arg *)arg;

	free(arg, M_KPROC);
	fbsdvfs_thread_init();
	ka.func(ka.arg);
	kthread_exit();
}

int
kproc_create(void (*func)(void *), void *arg, struct proc **newpp,
    int flags __unused, int pages __unused, const char *fmt, ...)
{
	struct kproc_arg *ka;
	struct proc *p;
	va_list ap;
	int error;

	p = malloc(sizeof(*p), M_KPROC, M_WAITOK | M_ZERO);
	mtx_init(&p->p_mtx, "process lock", NULL, MTX_DEF | MTX_DUPOK);
	TAILQ_INIT(&p->p_threads);
	p->p_flag = P_KPROC;
	p->p_state = PRS_NORMAL;
	p->p_ucred = &fbsdvfs_root_cred;
	va_start(ap, fmt);
	vsnprintf(p->p_comm, sizeof(p->p_comm), fmt, ap);
	va_end(ap);
	if (newpp != NULL)
		*newpp = p;
	ka = malloc(sizeof(*ka), M_KPROC, M_WAITOK);
	ka->func = func;
	ka->arg = arg;
	ka->p = p;
	error = kthread_add(kproc_main, ka, NULL, NULL, 0, 0, "%s",
	    p->p_comm);
	if (error != 0) {
		if (newpp != NULL)
			*newpp = NULL;
		free(ka, M_KPROC);
		mtx_destroy(&p->p_mtx);
		free(p, M_KPROC);
	}
	return (error);
}

void
kproc_start(const void *udata)
{
	const struct kproc_desc *kp = udata;
	int error;

	error = kproc_create((void (*)(void *))kp->func, NULL,
	    kp->global_procpp, 0, 0, "%s", kp->arg0);
	if (error != 0)
		panic("kproc_start: %s: error %d", kp->arg0, error);
}

int
kproc_resume(struct proc *p)
{

	PROC_LOCK(p);
	SIGDELSET(p->p_siglist, SIGSTOP);
	PROC_UNLOCK(p);
	wakeup(&p->p_siglist);
	return (0);
}

/* The process does not stop at a shutdown of the system: RS stops it. */
void
kproc_shutdown(void *arg __unused, int howto __unused)
{
}

void
kproc_suspend_check(struct proc *p)
{

	PROC_LOCK(p);
	while (SIGISMEMBER(p->p_siglist, SIGSTOP)) {
		wakeup(&p->p_siglist);
		msleep(&p->p_siglist, &p->p_mtx, PPAUSE, "kpsusp", 0);
	}
	PROC_UNLOCK(p);
}
