/*
 * A process that the kernel stops in its FPU trap must stop on all CPUs.
 *
 * To deliver a signal, PM stops the target with sys_stop(), then tells the
 * kernel to write the signal frame (sys_sigsend()). On SMP, the stop is a
 * request to the CPU of the target, and the kernel takes the FPU from the
 * target to save its state. Thus the target gets the FPU trap (#NM) at its
 * next floating-point instruction, and the next stop request often comes
 * to its CPU in this trap. If the CPU then returns to the target, the
 * target runs in user mode while PM has it stopped, and sys_sigsend()
 * finds no saved context: the kernel prints "sigsend an unsaved process"
 * and PM panics.
 *
 * The child counts with floating-point operations, and its signal handler
 * uses the FPU too. Three signaler processes send SIGUSR1, SIGUSR2 and
 * SIGHUP to the child for a fixed time. With different signals pending, PM
 * delivers them one after the other: it resumes the child and stops it
 * again at once, while the child is in the FPU trap after the resume. The
 * check passes if the child received signals and the system continued to
 * work. With one CPU, the check passes always.
 */
#include <sys/types.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define SIGNALERS	3
#define SECONDS		8

static const int signals[SIGNALERS] = { SIGUSR1, SIGUSR2, SIGHUP };

struct shared {
	volatile double count;		/* the work of the child */
	volatile long signals;		/* the signals that the child got */
};

static struct shared *sh;

static void
handler(int sig)
{
	volatile double d = sig;

	d *= 1.5;
	sh->signals++;
}

int
main(void)
{
	struct sigaction sa;
	pid_t child, sig_pid[SIGNALERS];
	time_t end;
	int i, status;

	sh = mmap(NULL, sizeof(*sh), PROT_READ | PROT_WRITE,
	    MAP_SHARED | MAP_ANON, -1, 0);
	if (sh == MAP_FAILED) {
		perror("mmap");
		return 2;
	}

	/* The child gets the handler from the parent. */
	sa.sa_handler = handler;
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = 0;
	for (i = 0; i < SIGNALERS; i++)
		sigaction(signals[i], &sa, NULL);

	if ((child = fork()) == -1) {
		perror("fork");
		return 2;
	}
	if (child == 0) {
		for (;;)
			sh->count += 1.0;
	}

	end = time(NULL) + SECONDS;
	for (i = 0; i < SIGNALERS; i++) {
		if ((sig_pid[i] = fork()) == -1) {
			perror("fork");
			kill(child, SIGKILL);
			return 2;
		}
		if (sig_pid[i] == 0) {
			while (time(NULL) < end)
				if (kill(child, signals[i]) == -1)
					_exit(1);
			_exit(0);
		}
	}
	for (i = 0; i < SIGNALERS; i++)
		waitpid(sig_pid[i], &status, 0);
	kill(child, SIGKILL);
	waitpid(child, &status, 0);

	printf("the child got %ld signals\n", sh->signals);
	printf("%s\n", sh->signals > 0 ? "PASS" : "FAIL");
	return sh->signals == 0;
}
