/*
 * The working directory, the root directory and the umask belong to the
 * process, not to a thread (POSIX).
 *
 * VFS has a slot for each thread, and each slot has a copy of the working
 * directory, the root directory and the umask. A change in one thread must
 * apply to all threads of the process: to the main thread, to a thread that
 * exists already, to a new thread, and to the child of a fork() from another
 * thread.
 */
#include <sys/stat.h>
#include <sys/wait.h>

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;
static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int step;

static void
check(int ok, const char *title)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	if (!ok)
		failures++;
}

static int
in_dir(const char *dir)
{
	char buf[256];

	return getcwd(buf, sizeof(buf)) != NULL && strcmp(buf, dir) == 0;
}

static int
mask_is(mode_t m)
{
	mode_t old = umask(m);

	umask(old);
	return old == m;
}

static void
wait_step(int n)
{
	pthread_mutex_lock(&mtx);
	while (step < n)
		pthread_cond_wait(&cv, &mtx);
	pthread_mutex_unlock(&mtx);
}

static void
set_step(int n)
{
	pthread_mutex_lock(&mtx);
	step = n;
	pthread_cond_broadcast(&cv);
	pthread_mutex_unlock(&mtx);
}

static void *
changer(void *arg)
{
	chdir("/tmp");
	umask(077);
	return NULL;
}

static int other_ok;

static void *
other(void *arg)
{
	/* This thread exists before the change. */
	set_step(1);
	wait_step(2);
	other_ok = in_dir("/tmp") && mask_is(077);
	return NULL;
}

static int new_ok;

static void *
newer(void *arg)
{
	new_ok = in_dir("/tmp") && mask_is(077);
	return NULL;
}

static void *
forker(void *arg)
{
	pid_t pid;
	int status;

	chdir("/usr");
	if ((pid = fork()) == 0)
		_exit(in_dir("/usr") ? 0 : 1);
	if (waitpid(pid, &status, 0) != pid)
		return (void *)0;
	return (void *)(long)(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static void *
forker_main_changed(void *arg)
{
	pid_t pid;
	int status;

	if ((pid = fork()) == 0)
		_exit(in_dir("/etc") ? 0 : 1);
	if (waitpid(pid, &status, 0) != pid)
		return (void *)0;
	return (void *)(long)(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

int
main(void)
{
	pthread_t t, o;
	void *r;

	chdir("/");
	umask(022);

	pthread_create(&o, NULL, other, NULL);
	wait_step(1);

	pthread_create(&t, NULL, changer, NULL);
	pthread_join(t, NULL);
	check(in_dir("/tmp"), "chdir in a thread changes the working directory "
	    "of the main thread");
	check(mask_is(077), "umask in a thread changes the umask of the main "
	    "thread");

	set_step(2);
	pthread_join(o, NULL);
	check(other_ok, "chdir and umask in a thread apply to a thread that "
	    "existed before");

	pthread_create(&t, NULL, newer, NULL);
	pthread_join(t, NULL);
	check(new_ok, "a new thread gets the working directory and umask of "
	    "the process");

	pthread_create(&t, NULL, forker, NULL);
	pthread_join(t, &r);
	check(r != NULL && in_dir("/usr"), "the child of a fork in a thread "
	    "gets the working directory of that thread's chdir");

	chdir("/etc");
	pthread_create(&t, NULL, forker_main_changed, NULL);
	pthread_join(t, &r);
	check(r != NULL, "the child of a fork in a thread gets the working "
	    "directory that the main thread set");

	return failures != 0;
}
