/*
 * dlclose_atexit: a handler that a shared object registers with atexit(3)
 * runs when dlclose(3) unloads the object, not at exit(3).
 *
 * Root cause: atexit() registered the handler without the DSO handle of
 * its object. dlclose() runs __cxa_finalize() with the DSO handle of the
 * object, which runs only the handlers of that DSO. Thus the handler
 * stayed in the list, and exit() called it after the object was
 * unmapped: the X server got SIGSEGV after a clean shutdown (Mesa
 * registers atexit handlers in its DRI driver, and the GLX module unloads
 * the driver).
 *
 * The check runs a child that loads dlclose_atexit_mod.so, unloads it
 * and exits. The handler must run once, before the exit, and the child
 * must exit with status 0.
 */
#include <sys/wait.h>

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int
main(void)
{
	char buf[512];
	int fds[2], status, failures = 0;
	ssize_t n, len = 0;
	pid_t pid;

	alarm(30);
	if (pipe(fds) == -1) {
		perror("FAIL: pipe");
		return 1;
	}
	pid = fork();
	if (pid == 0) {
		void *h;

		dup2(fds[1], 1);
		h = dlopen("./dlclose_atexit_mod.so", RTLD_NOW);
		if (h == NULL) {
			printf("dlopen: %s\n", dlerror());
			_exit(2);
		}
		dlclose(h);
		write(1, "unloaded\n", 9);
		exit(0);
	}
	close(fds[1]);
	while ((n = read(fds[0], buf + len, sizeof(buf) - 1 - len)) > 0)
		len += n;
	buf[len] = '\0';
	waitpid(pid, &status, 0);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		printf("FAIL: the process exits with status 0 after dlclose "
		    "(status 0x%x)\n", status);
		failures++;
	}
	if (strcmp(buf, "dlclose_atexit: the handler runs\nunloaded\n") != 0) {
		printf("FAIL: the handler runs once, at dlclose; output:\n%s",
		    buf);
		failures++;
	}
	if (failures == 0)
		printf("dlclose_atexit: all checks pass\n");
	return failures != 0;
}
