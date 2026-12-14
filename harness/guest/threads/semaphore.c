/*
 * Check POSIX semaphores. The IPC server keeps them (the _ksem_* calls), so
 * processes can share them: unnamed semaphores with pshared across fork(2),
 * and named semaphores (sem_open). The server releases the semaphores of a
 * process when the process ends.
 */
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define NAME	"/mxh_sem_test"

static int failures;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	if (!ok)
		failures++;
}

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static sem_t thread_sem;

static void *poster(void *arg)
{
	usleep(100000);
	sem_post(&thread_sem);
	return NULL;
}

static void threads(void)
{
	pthread_t t;
	int value = -1;

	sem_init(&thread_sem, 0, 0);
	pthread_create(&t, NULL, poster, NULL);
	check("sem_wait waits for a post from another thread",
	    sem_wait(&thread_sem) == 0);
	pthread_join(t, NULL);
	sem_post(&thread_sem);
	sem_post(&thread_sem);
	check("sem_getvalue gives the value",
	    sem_getvalue(&thread_sem, &value) == 0 && value == 2);
	check("sem_trywait takes a post", sem_trywait(&thread_sem) == 0);
	sem_trywait(&thread_sem);
	check("sem_trywait gives EAGAIN at 0",
	    sem_trywait(&thread_sem) == -1 && errno == EAGAIN);
	check("sem_destroy", sem_destroy(&thread_sem) == 0);
}

static void timeout(void)
{
	sem_t s;
	struct timespec ts;
	double start, t;
	int r;

	sem_init(&s, 0, 0);
	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_nsec += 300000000;
	if (ts.tv_nsec >= 1000000000) {
		ts.tv_sec++;
		ts.tv_nsec -= 1000000000;
	}
	start = now();
	r = sem_timedwait(&s, &ts);
	t = now() - start;
	check("sem_timedwait times out with ETIMEDOUT",
	    r == -1 && errno == ETIMEDOUT && t >= 0.25 && t < 2);
	sem_destroy(&s);
}

static void pshared(void)
{
	sem_t s;
	pid_t pid;
	int status;

	check("sem_init with pshared", sem_init(&s, 1, 0) == 0);
	if ((pid = fork()) == 0) {
		usleep(100000);
		_exit(sem_post(&s) == 0 ? 0 : 1);
	}
	check("a child process posts a pshared semaphore",
	    sem_wait(&s) == 0);
	waitpid(pid, &status, 0);
	sem_destroy(&s);
}

static void named(void)
{
	sem_t *s, *again;
	pid_t pid;
	int status;

	sem_unlink(NAME);
	s = sem_open(NAME, O_CREAT | O_EXCL, 0600, 0);
	check("sem_open makes a named semaphore", s != SEM_FAILED);
	check("sem_open with O_EXCL fails for an existing name",
	    sem_open(NAME, O_CREAT | O_EXCL, 0600, 0) == SEM_FAILED &&
	    errno == EEXIST);
	again = sem_open(NAME, 0);
	check("sem_open of the same name gives the same semaphore",
	    again == s);
	if ((pid = fork()) == 0) {
		sem_t *c = sem_open(NAME, 0);

		usleep(100000);
		_exit(c != SEM_FAILED && sem_post(c) == 0 ? 0 : 1);
	}
	check("another process posts a named semaphore", sem_wait(s) == 0);
	waitpid(pid, &status, 0);
	check("sem_unlink removes the name", sem_unlink(NAME) == 0);
	check("sem_open without O_CREAT fails after sem_unlink",
	    sem_open(NAME, 0) == SEM_FAILED && errno == ENOENT);
	check("the unlinked semaphore works until sem_close",
	    sem_post(s) == 0 && sem_wait(s) == 0);
	check("sem_close", sem_close(s) == 0);
}

static void on_alarm(int sig)
{
}

static void signal_interrupts(void)
{
	struct sigaction sa;
	sem_t s;
	int r;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_alarm;
	sigaction(SIGALRM, &sa, NULL);
	sem_init(&s, 0, 0);
	alarm(1);
	r = sem_wait(&s);
	check("a signal interrupts sem_wait with EINTR",
	    r == -1 && errno == EINTR);
	sem_destroy(&s);
}

/* Processes that end without sem_destroy must not use up the semaphores
 * of the server.
 */
static void cleanup_at_exit(void)
{
	sem_t s[100];
	pid_t pid;
	int i, round, status, ok = 1;

	for (round = 0; round < 4 && ok; round++) {
		if ((pid = fork()) == 0) {
			for (i = 0; i < 100; i++)
				if (sem_init(&s[i], 1, 0) != 0)
					_exit(1);
			_exit(0);
		}
		waitpid(pid, &status, 0);
		ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
	}
	check("the semaphores of a process go when it ends", ok);
}

int
main(void)
{

	threads();
	timeout();
	pshared();
	named();
	signal_interrupts();
	cleanup_at_exit();
	return failures != 0;
}
