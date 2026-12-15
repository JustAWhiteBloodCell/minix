/*
 * Check kernel threads made with _lwp_create(2).
 *
 * The program prints one line for each check and exits with status 0 only
 * if all checks pass. Each check that can hang runs in a child process, so
 * that the parent can report it.
 *
 * On x86_64 the start function takes its argument in %rdi, and it must
 * start with %rsp 8 bytes below a multiple of 16, as after a 'call'. When
 * it returns, the code that ends the thread needs the same alignment.
 */
#include <sys/tls.h>
#include <sys/wait.h>
#include <lwp.h>
#include <stdint.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>
#include <unistd.h>

#define STACK_SIZE	(64 * 1024)
#define CHILD_SECONDS	10

static __thread int tls_value = 1;

static volatile int shared_value;
static volatile int thread_done;
static volatile pid_t thread_pid;
static volatile int thread_tls_value;
static volatile int thread_tls_unique;
static volatile long thread_arg;
static volatile uintptr_t thread_frame;
static volatile uintptr_t stack_top;	/* end of the last thread stack */
static int pipe_fds[2];

static int failures;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	failures += !ok;
}

/* Start 'func(arg)' in a new thread. Return 0 on success. */
static int start_thread(void (*func)(void *), void *arg)
{
	ucontext_t uc;
	struct tls_tcb *tcb;
	char *stack;
	lwpid_t lid;

	if ((stack = malloc(STACK_SIZE)) == NULL)
		return -1;
	if ((tcb = _rtld_tls_allocate()) == NULL)
		return -1;
	stack_top = (uintptr_t)stack + STACK_SIZE;
	_lwp_makecontext(&uc, func, arg, tcb, stack, STACK_SIZE);
	return _lwp_create(&uc, 0, &lid);
}

/* Wait until 'flag' is set or 'seconds' pass. Return the flag. */
static int wait_for(volatile int *flag, int seconds)
{
	int i;

	for (i = 0; i < seconds * 100 && !*flag; i++)
		usleep(10000);
	return *flag;
}

/* Run 'func' in a child process. Return the wait status of the child. */
static int in_child(int (*func)(void))
{
	pid_t pid;
	int status, i;

	if ((pid = fork()) == 0)
		_exit(func());
	for (i = 0; i < CHILD_SECONDS * 100; i++) {
		if (waitpid(pid, &status, WNOHANG) == pid)
			return status;
		usleep(10000);
	}
	kill(pid, SIGKILL);
	waitpid(pid, &status, 0);
	return -1;
}

static void simple_thread(void *arg)
{
	thread_arg = (long)arg;
	thread_frame = (uintptr_t)__builtin_frame_address(0);
	shared_value = (int)(long)arg;
	thread_pid = getpid();
	thread_tls_value = tls_value;
	tls_value = 2;
	thread_tls_unique = (_lwp_getprivate() != NULL &&
	    *(void **)_lwp_getprivate() == _lwp_getprivate());
	thread_done = 1;
}

/* Start a thread that returns from its start function, then let it end. */
static int check_return(void)
{
	thread_done = 0;
	if (start_thread(simple_thread, (void *)7L) != 0)
		return 1;
	if (!wait_for(&thread_done, 5))
		return 2;
	usleep(200000);
	return 0;
}

static void reader_thread(void *arg)
{
	char c;

	(void)arg;
	if (read(pipe_fds[0], &c, 1) == 1 && c == 'x')
		thread_done = 1;
}

/* A thread blocks in read(2) on a pipe. The leader keeps running. */
static int check_blocking_read(void)
{
	volatile int counter = 0;
	int i;

	thread_done = 0;
	if (pipe(pipe_fds) != 0 || start_thread(reader_thread, NULL) != 0)
		return 2;
	for (i = 0; i < 100000; i++)
		counter++;
	usleep(100000);
	if (thread_done)
		return 3;
	if (write(pipe_fds[1], "x", 1) != 1)
		return 4;
	return wait_for(&thread_done, 5) ? 0 : 5;
}

/* The leader calls exit(2) while a thread blocks in read(2). */
static int check_exit_with_thread(void)
{
	if (pipe(pipe_fds) != 0 || start_thread(reader_thread, NULL) != 0)
		return 2;
	usleep(100000);
	exit(3);
}

static void exiting_thread(void *arg)
{
	(void)arg;
	exit(4);
}

/* A thread calls exit(2) while the leader sleeps. */
static int check_thread_exit_ends_process(void)
{
	if (start_thread(exiting_thread, NULL) != 0)
		return 2;
	sleep(5);
	return 5;
}

static void late_thread(void *arg)
{
	(void)arg;
	usleep(200000);
	shared_value = 1;
}

/* The leader ends before the thread: the process exits with status 0. */
static int check_leader_exits_first(void)
{
	if (start_thread(late_thread, NULL) != 0)
		return 2;
	_lwp_exit();
	return 6;
}

static void signalled_thread(void *arg)
{
	(void)arg;
	for (;;)
		pause();
}

/* SIGTERM to the process ends the leader and its threads. */
static int check_kill(void)
{
	if (start_thread(signalled_thread, NULL) != 0)
		return 2;
	kill(getpid(), SIGTERM);
	sleep(5);
	return 5;
}

int main(void)
{
	int status;

	setvbuf(stdout, NULL, _IONBF, 0);

	check("thread starts", start_thread(simple_thread, (void *)7L) == 0);
	check("thread runs", wait_for(&thread_done, 5));
	check("the start function gets its argument", thread_arg == 7);
#ifdef __x86_64__
	/* The frame pointer is %rsp at entry minus 8 (the push of %rbp). */
	check("the start function has the stack alignment of the ABI",
	    thread_frame % 16 == 0);
	/* The return address is at the aligned top minus 8; %rbp is below
	 * it. A thread that starts at another %rsp cannot return.
	 */
	check("the start function starts at the stack pointer of the context",
	    thread_frame == (stack_top & ~(uintptr_t)15) - 16);
#endif
	check("thread shares memory", shared_value == 7);
	check("thread has the PID of the process", thread_pid == getpid());
	check("thread has a TLS block", thread_tls_unique);
	check("TLS variable of thread has its initial value",
	    thread_tls_value == 1);
	check("thread does not change TLS variable of leader", tls_value == 1);

	status = in_child(check_return);
	check("a thread ends when its start function returns",
	    status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0);

	status = in_child(check_blocking_read);
	check("read(2) in a thread does not stop the leader",
	    status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0);
	if (status != 0)
		printf("      wait status 0x%x\n", status);

	status = in_child(check_exit_with_thread);
	check("exit(2) of leader ends the threads",
	    status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 3);

	status = in_child(check_thread_exit_ends_process);
	check("exit(2) of a thread ends the process",
	    status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 4);

	status = in_child(check_leader_exits_first);
	check("_lwp_exit(2) of leader waits for the threads",
	    status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0);

	status = in_child(check_kill);
	check("SIGTERM ends the process and its threads",
	    status != -1 && WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM);

	return failures != 0;
}
