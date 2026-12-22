/*
 * Check that select(2) ends when a different thread of the process closes
 * the last descriptor of a file that the select call watches.
 *
 * Root cause of an issue: a select slot of VFS keeps a pointer to the filp
 * of each descriptor, but does not count as a user of the filp. When a
 * different thread closed the descriptor, the filp became free while the
 * select call still waited on it, and the next open used the filp again.
 * When the select call ended (its time-out), VFS took the filp out of the
 * select call and decreased the count of select users of the new file
 * from 0: "select.c: assert f->filp_selectors > 0 failed" in
 * select_cancel_filp(), and VFS and then the kernel stopped. curl (which
 * closes descriptors in its resolver thread) stopped a real computer this
 * way during a long download.
 *
 * The check: thread 1 selects on the read end of a pipe, with a time-out of
 * 3 s. Thread 2 closes that read end, and opens files that can take the
 * free filp. The select call must end at once with EBADF, as a new scan of
 * its descriptors would. Before the fix it waited for its time-out, with the
 * closed filp in its slot (and then VFS stopped).
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <unistd.h>

#define ROUNDS	20

static int p[2];

static double now(void)
{
	struct timeval tv;

	gettimeofday(&tv, NULL);
	return tv.tv_sec + tv.tv_usec / 1e6;
}

static void *closer(void *arg)
{
	int i, fds[8];

	(void)arg;
	usleep(50000);		/* thread 1 is in select() now */
	close(p[0]);
	for (i = 0; i < 8; i++)
		fds[i] = open("/etc/passwd", O_RDONLY);
	for (i = 0; i < 8; i++)
		if (fds[i] >= 0)
			close(fds[i]);
	return NULL;
}

int main(void)
{
	struct timeval tv;
	pthread_t t;
	fd_set r;
	double start, secs;
	int i, n, e, fail = 0;

	alarm(120);
	for (i = 0; i < ROUNDS; i++) {
		if (pipe(p) != 0) {
			perror("pipe");
			return 1;
		}
		pthread_create(&t, NULL, closer, NULL);
		FD_ZERO(&r);
		FD_SET(p[0], &r);
		tv.tv_sec = 3;
		tv.tv_usec = 0;
		start = now();
		n = select(p[0] + 1, &r, NULL, NULL, &tv);
		e = errno;
		secs = now() - start;
		pthread_join(t, NULL);
		close(p[1]);
		if (n != -1 || e != EBADF || secs > 1.0) {
			printf("FAIL: round %d: select returned %d (%s) after "
			    "%.2f s, not -1 (EBADF) at once\n", i, n,
			    n == -1 ? strerror(e) : "no error", secs);
			fail = 1;
			break;
		}
	}
	if (!fail)
		printf("ok: select ends with EBADF when a different thread "
		    "closes its descriptor (%d rounds)\n", ROUNDS);
	return fail;
}
