/*
 * Measure how the message hand-offs of the kernel scale, without the work and
 * the locks of a real server. poolbench.sh starts this program as a service.
 *
 * Server: poolbench server. A thread of the receive pool for each CPU sends
 * each request back at once (POOLREPLYREC), as the threads of VFS do.
 *
 * Client: poolbench client OUT LABEL START SECONDS. From the time START (seconds since 1970), for
 * SECONDS, it sends requests with SENDREC to the server LABEL. Then it writes
 * the calls of each second to OUT. Each client runs on its own CPU, where a
 * thread of the server waits: no message goes to a different CPU. Thus the
 * calls of all clients together must grow with the number of clients; what
 * is missing is the time that the CPUs wait for each other in the kernel.
 */
#include <minix/drivers.h>
#include <minix/ds.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MAX_THREADS	32
#define PB_REQ		0x7100
#define CLOCK_CALLS	256	/* the calls between two reads of the clock */

static double
now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_REALTIME, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void *
pool_thread(void *arg)
{
	message m;
	int r, st;

	(void)arg;
	r = _ipc_pool_receive(ANY, &m, &st);
	for (;;) {
		if (r == OK && m.m_type == PB_REQ)
			r = _ipc_pool_replyrec(m.m_source, &m, &st);
		else
			r = _ipc_pool_receive(ANY, &m, &st);
	}
	return NULL;
}

static void
server(void)
{
	pthread_t t;
	long i, ncpu = sysconf(_SC_NPROCESSORS_ONLN);

	for (i = 0; i < ncpu && i < MAX_THREADS; i++)
		if (pthread_create(&t, NULL, pool_thread, NULL) != 0)
			printf("poolbench: pthread_create failed\n");
}

static void
client(const char *path, const char *label, double start, double seconds)
{
	unsigned long calls = 0;
	double t0, t;
	endpoint_t srv;
	message m;
	FILE *out;
	int i, r;

	if ((out = fopen(path, "w")) == NULL)
		return;
	if ((r = ds_retrieve_label_endpt(label, &srv)) != OK) {
		fprintf(out, "FAIL: no endpoint for %s: %d\n", label, r);
		fclose(out);
		return;
	}
	memset(&m, 0, sizeof(m));
	while (now() < start)
		;
	t0 = now();
	do {
		for (i = 0; i < CLOCK_CALLS; i++) {
			m.m_type = PB_REQ;
			if ((r = ipc_sendrec(srv, &m)) != OK) {
				fprintf(out, "FAIL: SENDREC gave %d\n", r);
				fclose(out);
				return;
			}
		}
		calls += CLOCK_CALLS;
	} while ((t = now() - t0) < seconds);
	fprintf(out, "%.0f\n", calls / t);
	fclose(out);
}

int
main(int argc, char **argv)
{
	message m;
	int st;

	sef_startup();
	if (argc > 1 && strcmp(argv[1], "server") == 0)
		server();
	else if (argc > 5)
		client(argv[2], argv[3], atof(argv[4]), atof(argv[5]));
	for (;;)
		sef_receive_status(ANY, &m, &st);
}
