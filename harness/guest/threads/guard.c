/*
 * Check the guard page of a thread stack. libpthread puts a page without
 * access (mprotect(2) with PROT_NONE) below each stack that it allocates,
 * so that a stack overflow gives SIGSEGV and does not write into other
 * memory.
 */
#include <sys/wait.h>

#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;
static sigjmp_buf env;
static pthread_attr_t thread_attr;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	if (!ok)
		failures++;
}

static void on_segv(int sig)
{
	siglongjmp(env, 1);
}

static void *get_attr(void *arg)
{
	pthread_attr_get_np(pthread_self(), &thread_attr);
	return NULL;
}

static int depth(int n)
{
	volatile char buf[1024];

	buf[0] = (char)n;
	return depth(n + 1) + buf[0];
}

static void *overflow(void *arg)
{
	return (void *)(long)depth(0);
}

int
main(void)
{
	struct sigaction sa;
	pthread_t t;
	pthread_attr_t attr;
	volatile char *guard;
	void *stack;
	size_t stacksize, guardsize = 0, pg;
	int status, faulted;
	pid_t pid;

	pg = (size_t)sysconf(_SC_PAGESIZE);
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_segv;
	sigaction(SIGSEGV, &sa, NULL);

	pthread_create(&t, NULL, get_attr, NULL);
	pthread_join(t, NULL);
	pthread_attr_getguardsize(&thread_attr, &guardsize);
	check("a thread stack has a guard page", guardsize == pg);

	/* Look at the guard page of a thread that runs. */
	pthread_attr_init(&attr);
	pthread_create(&t, &attr, get_attr, NULL);
	pthread_join(t, NULL);
	pthread_attr_getstack(&thread_attr, &stack, &stacksize);
	guard = (volatile char *)stack - pg;
	faulted = 0;
	if (sigsetjmp(env, 1))
		faulted = 1;
	else
		(void)*guard;
	check("the guard page below the stack has no access", faulted);

	/* A stack overflow ends the process with SIGSEGV. */
	if ((pid = fork()) == 0) {
		signal(SIGSEGV, SIG_DFL);
		pthread_create(&t, NULL, overflow, NULL);
		pthread_join(t, NULL);
		_exit(0);
	}
	waitpid(pid, &status, 0);
	check("a stack overflow in a thread gives SIGSEGV",
	    WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV);
	return failures != 0;
}
