/*
 * Check that a read of a pipe ends when a different thread of the process
 * closes the descriptor.
 *
 * Root cause of an issue: a read of an empty pipe suspends the thread in
 * VFS with only the descriptor number (fp_pipe.fd). Threads share the
 * descriptor table, so a different thread can close the descriptor while
 * the read waits. Then:
 *  - a write or the close of the other end looks for the reader through
 *    the descriptor (release()), does not find it, and the read waits
 *    forever;
 *  - if a write revived the reader first, the worker that continues the
 *    read (do_pending_pipe()) found no filp: "main.c: assert f != NULL
 *    failed", and VFS and the system stopped. The VFS stress check
 *    (vfs_race.c) found this.
 *
 * Part 1: a thread reads an empty pipe, and a different thread closes the
 * read end. The read must end with EBADF. Before the fix it did not end.
 * Part 2: for many rounds, a write and a close of the read end come at the
 * same time while a thread reads. The read must give the byte, the end of
 * the file or EBADF, and VFS must continue.
 */
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define ROUNDS	500

static int p[2];
static pthread_barrier_t bar;
static volatile int part, round_;

static void timeout(int sig)
{
	char buf[128];
	int n;

	(void)sig;
	n = snprintf(buf, sizeof(buf), "FAIL: part %d, round %d: the read "
	    "did not end in 5 s\n", part, round_);
	(void)write(1, buf, n);
	_exit(1);
}

static void *reader(void *arg)
{
	char c;
	ssize_t r;

	(void)arg;
	r = read(p[0], &c, 1);
	if (part == 1 && r == -1 && errno == EBADF)
		return NULL;
	if (part == 2 && (r == 1 || r == 0 || (r == -1 && errno == EBADF)))
		return NULL;
	printf("FAIL: part %d, round %d: read returned %zd (%s)\n", part,
	    round_, r, r < 0 ? strerror(errno) : "no error");
	return (void *)1;
}

static void *closer(void *arg)
{
	(void)arg;
	if (part == 2)
		pthread_barrier_wait(&bar);	/* with the write */
	close(p[0]);
	return NULL;
}

int main(void)
{
	pthread_t t, c;
	void *res;
	int i;

	signal(SIGALRM, timeout);
	signal(SIGPIPE, SIG_IGN);

	part = 1;
	for (i = 0; i < 5; i++) {
		round_ = i;
		alarm(5);
		if (pipe(p) != 0) {
			perror("pipe");
			return 1;
		}
		pthread_create(&t, NULL, reader, NULL);
		usleep(20000);		/* the reader waits in read() now */
		pthread_create(&c, NULL, closer, NULL);
		pthread_join(c, NULL);
		pthread_join(t, &res);
		close(p[1]);
		if (res != NULL)
			return 1;
	}

	part = 2;
	for (i = 0; i < ROUNDS; i++) {
		round_ = i;
		alarm(5);
		if (pipe(p) != 0) {
			perror("pipe");
			return 1;
		}
		pthread_barrier_init(&bar, NULL, 2);
		pthread_create(&t, NULL, reader, NULL);
		pthread_create(&c, NULL, closer, NULL);
		usleep(1000);		/* the reader waits in read() now */
		pthread_barrier_wait(&bar);
		(void)write(p[1], "x", 1);
		pthread_join(c, NULL);
		close(p[1]);	/* if the write failed, the reader gets the end */
		pthread_join(t, &res);
		pthread_barrier_destroy(&bar);
		if (res != NULL)
			return 1;
	}
	alarm(0);
	printf("ok: a close by a different thread ends a read of a pipe "
	    "(%d rounds with a write)\n", ROUNDS);
	return 0;
}
