/*
 * A program that is not linked with libpthread loads a module that needs
 * libpthread (dlopen). Then sched_yield() in the module must return.
 *
 * Root cause: a libpthread that comes with dlopen() is not initialized,
 * because libc has called __libc_thr_init() before. Thus __uselibcstub
 * stays 1, and the functions of libpthread call the stubs of libc. For
 * sched_yield(), the stub path of pthread__sched_yield() called
 * __libc_thr_yield(). The dynamic linker binds that name to the strong
 * alias in libpthread, which is pthread__sched_yield() itself, not to the
 * weak stub in libc. The function then jumped to itself for ever. The
 * intel driver of Xorg (SNA) calls sched_yield() when the GPU is busy
 * (EAGAIN from EXECBUFFER2), and Xorg used all of one CPU and stopped.
 *
 * The program calls sched_yield() through the module, in a child process
 * with a time limit. Compile dlpthread_mod.c as dlpthread_mod.so, with
 * libpthread.
 */
#include <sys/wait.h>

#include <dlfcn.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int
main(void)
{
	int (*yield)(int);
	void *mod;
	pid_t pid;
	int status;

	pid = fork();
	if (pid < 0) {
		printf("FAIL: fork\n");
		return 1;
	}
	if (pid == 0) {
		alarm(10);
		if ((mod = dlopen("./dlpthread_mod.so", RTLD_NOW)) == NULL) {
			printf("FAIL: dlopen: %s\n", dlerror());
			_exit(2);
		}
		if ((yield = (int (*)(int))dlsym(mod, "mod_yield")) == NULL) {
			printf("FAIL: dlsym: %s\n", dlerror());
			_exit(2);
		}
		if (yield(1000) != 0) {
			printf("FAIL: sched_yield gave an error\n");
			_exit(2);
		}
		_exit(0);
	}
	if (waitpid(pid, &status, 0) != pid) {
		printf("FAIL: waitpid\n");
		return 1;
	}
	if (WIFSIGNALED(status) && WTERMSIG(status) == SIGALRM) {
		printf("FAIL: sched_yield in a module with libpthread did not "
		    "return in 10 seconds\n");
		return 1;
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		printf("FAIL: the child stopped with status %#x\n", status);
		return 1;
	}
	printf("ok\n");
	return 0;
}
