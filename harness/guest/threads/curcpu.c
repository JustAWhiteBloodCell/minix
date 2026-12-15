/*
 * Check the lwpctl(2) structure of a thread. The kernel writes the CPU of
 * each thread in it at each context switch: a thread that runs sees its
 * CPU, and the structure of a thread that sleeps has LWPCTL_CPU_NONE.
 * libpthread uses this to spin for a lock only while the owner runs.
 */
#include <sys/lwpctl.h>

#include <lwp.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

static int failures;
static struct lwpctl *volatile sleeper_ctl;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	if (!ok)
		failures++;
}

static void *sleeper(void *arg)
{
	struct lwpctl *ctl;

	_lwp_ctl(LWPCTL_FEATURE_CURCPU, &ctl);
	sleeper_ctl = ctl;
	sleep(1);
	return NULL;
}

int
main(void)
{
	struct lwpctl *ctl, *again;
	pthread_t t;
	int pctr;

	check("_lwp_ctl gives a structure",
	    _lwp_ctl(LWPCTL_FEATURE_CURCPU | LWPCTL_FEATURE_PCTR, &ctl) == 0);
	check("a thread that runs sees its CPU", ctl->lc_curcpu >= 0);
	check("pthread_curcpu_np gives the CPU",
	    pthread_curcpu_np() == (unsigned int)ctl->lc_curcpu);

	pctr = ctl->lc_pctr;
	usleep(20000);
	check("a context switch increments lc_pctr", ctl->lc_pctr != pctr);

	_lwp_ctl(LWPCTL_FEATURE_CURCPU, &again);
	check("_lwp_ctl gives the same structure again", again == ctl);

	pthread_create(&t, NULL, sleeper, NULL);
	while (sleeper_ctl == NULL)
		usleep(10000);
	usleep(100000);
	check("each thread has its own structure", sleeper_ctl != ctl);
	check("a thread that sleeps has LWPCTL_CPU_NONE",
	    sleeper_ctl->lc_curcpu == LWPCTL_CPU_NONE);
	pthread_join(t, NULL);
	return failures != 0;
}
