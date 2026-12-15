/*
 * Check sigaltstack(2): a handler with SA_ONSTACK runs on the alternate
 * signal stack, also after a stack overflow; other handlers and new threads
 * do not use it.
 */
#include <sys/wait.h>

#include <errno.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;
static char *altstack;
static volatile char *handler_local;
static volatile int handler_flags, handler_eperm;
static sigjmp_buf overflow_env;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	fflush(stdout);
	if (!ok)
		failures++;
}

static int on_altstack(volatile char *p)
{
	return p > altstack && p <= altstack + SIGSTKSZ;
}

static void handler(int sig)
{
	volatile char local;
	stack_t ss, now;

	handler_local = &local;
	if (sigaltstack(NULL, &now) == 0)
		handler_flags = now.ss_flags;
	if (sig == SIGUSR1) {
		/* On the alternate stack: a change must fail. */
		memset(&ss, 0, sizeof(ss));
		ss.ss_flags = SS_DISABLE;
		handler_eperm = (sigaltstack(&ss, NULL) == -1 &&
		    errno == EPERM);
	}
}

static void segv_handler(int sig)
{
	volatile char local;

	handler_local = &local;
	siglongjmp(overflow_env, 1);
}

static int recurse(int n)
{
	volatile char buf[1024];

	buf[0] = (char) n;
	return recurse(n + 1) + buf[0];
}

static char thread_altstack[SIGSTKSZ];

/* A thread sets its own stack and forks: the child must have the stack of
 * this thread, not the stack of the main thread.
 */
static void *thread_fork(void *arg)
{
	stack_t ss, old;
	pid_t pid;
	int status;

	ss.ss_sp = thread_altstack;
	ss.ss_size = sizeof(thread_altstack);
	ss.ss_flags = 0;
	if (sigaltstack(&ss, NULL) != 0)
		return (void *) 0;
	pid = fork();
	if (pid == 0) {
		_exit(sigaltstack(NULL, &old) == 0 &&
		    old.ss_sp == thread_altstack ? 0 : 1);
	}
	return (void *) (long) (waitpid(pid, &status, 0) == pid &&
	    WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static void *thread_main(void *arg)
{
	stack_t ss;

	if (sigaltstack(NULL, &ss) != 0)
		return (void *) 0;
	return (void *) (long) (ss.ss_flags == SS_DISABLE);
}

int main(void)
{
	struct sigaction sa;
	stack_t ss, old;
	pthread_t t;
	void *res;
	pid_t pid;
	int status;

	check("a process starts without an alternate stack",
	    sigaltstack(NULL, &old) == 0 && old.ss_flags == SS_DISABLE);

	altstack = malloc(SIGSTKSZ);
	ss.ss_sp = altstack;
	ss.ss_size = MINSIGSTKSZ - 1;
	ss.ss_flags = 0;
	errno = 0;
	check("a stack smaller than MINSIGSTKSZ fails with ENOMEM",
	    sigaltstack(&ss, NULL) == -1 && errno == ENOMEM);
	ss.ss_size = SIGSTKSZ;
	ss.ss_flags = SS_ONSTACK;
	errno = 0;
	check("a bad flag fails with EINVAL",
	    sigaltstack(&ss, NULL) == -1 && errno == EINVAL);
	ss.ss_flags = 0;
	check("sigaltstack sets the stack", sigaltstack(&ss, NULL) == 0);
	check("sigaltstack gives the stack back",
	    sigaltstack(NULL, &old) == 0 && old.ss_sp == altstack &&
	    old.ss_size == SIGSTKSZ && old.ss_flags == 0);

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = handler;
	sa.sa_flags = SA_ONSTACK;
	sigaction(SIGUSR1, &sa, NULL);
	sa.sa_flags = 0;
	sigaction(SIGUSR2, &sa, NULL);

	handler_local = NULL;
	raise(SIGUSR1);
	check("a handler with SA_ONSTACK runs on the alternate stack",
	    handler_local != NULL && on_altstack(handler_local));
	check("sigaltstack in the handler gives SS_ONSTACK",
	    handler_flags == SS_ONSTACK);
	check("the stack cannot change while it is in use (EPERM)",
	    handler_eperm);

	handler_local = NULL;
	raise(SIGUSR2);
	check("a handler without SA_ONSTACK runs on the normal stack",
	    handler_local != NULL && !on_altstack(handler_local));

	check("a new thread has no alternate stack",
	    pthread_create(&t, NULL, thread_main, NULL) == 0 &&
	    pthread_join(t, &res) == 0 && res == (void *) 1);

	check("fork in a thread copies the stack of that thread",
	    pthread_create(&t, NULL, thread_fork, NULL) == 0 &&
	    pthread_join(t, &res) == 0 && res == (void *) 1);

	pid = fork();
	if (pid == 0) {
		_exit(sigaltstack(NULL, &old) == 0 && old.ss_sp == altstack &&
		    old.ss_flags == 0 ? 0 : 1);
	}
	check("a child of fork has the alternate stack of the parent",
	    waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
	    WEXITSTATUS(status) == 0);

	/* A stack overflow: the handler of SIGSEGV can run only on the
	 * alternate stack.
	 */
	pid = fork();
	if (pid == 0) {
		sa.sa_handler = segv_handler;
		sa.sa_flags = SA_ONSTACK;
		sigaction(SIGSEGV, &sa, NULL);
		if (sigsetjmp(overflow_env, 1) == 0)
			recurse(0);
		_exit(on_altstack(handler_local) ? 0 : 2);
	}
	check("a SIGSEGV handler runs on the alternate stack after a stack "
	    "overflow", waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
	    WEXITSTATUS(status) == 0);

	return failures ? 1 : 0;
}
