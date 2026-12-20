/*
 * Check the receive pool of a system service (docs/service-threads.md):
 * threads of a service take the requests that other processes send to the
 * leader of the service, and reply as the leader. pool.sh starts one
 * server and two clients.
 *
 * Server: pool_drv server OUT. The leader makes POOL_THREADS threads that
 * receive with POOLRECV and reply with POOLSENDNB. The leader receives
 * with RECEIVE; it answers a request too, but marks the reply.
 *
 * Client: pool_drv client OUT LABEL. It sends ROUNDS requests with SENDREC
 * and ROUNDS requests with SENDA to the server LABEL, and checks each
 * reply: it comes from the endpoint of the server, and a thread of the
 * pool (not the leader) did the work. It writes the count of requests of
 * each thread, then "done".
 *
 * Root cause of the work: without the pool, a thread of a service receives
 * only messages to its own endpoint. Each request goes to the leader, and
 * the leader gives it to a worker thread and takes the reply back: two
 * hand-offs for each request (the i915 service).
 */
#include <minix/drivers.h>
#include <minix/ds.h>
#include <pthread.h>
#include <sched.h>
#include <lwp.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define POOL_THREADS	2
#define ROUNDS		2000
#define PT_REQ		0x7100
#define PT_REPLY	0x7101

static FILE *out;
static int failures;

static void
report(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vfprintf(out, fmt, ap);
	va_end(ap);
	fflush(out);
}

static void
fail(const char *fmt, ...)
{
	va_list ap;

	fprintf(out, "FAIL: ");
	va_start(ap, fmt);
	vfprintf(out, fmt, ap);
	va_end(ap);
	fflush(out);
	failures++;
}

static void *
pool_thread(void *arg)
{
	message m;
	int r, st, tries;

	(void)arg;
	for (;;) {
		if ((r = _ipc_pool_receive(ANY, &m, &st)) != OK) {
			fail("POOLRECV gave %d\n", r);
			return NULL;
		}
		if (m.m_type != PT_REQ)
			continue;
		m.m_type = PT_REPLY;
		m.m_u32.data[0] = _lwp_self();
		/* After SENDA, the client can still be on its way to the
		 * receive: then the send is not ready yet.
		 */
		for (tries = 0; (r = _ipc_pool_sendnb(m.m_source, &m)) ==
		    ENOTREADY && tries < 100000; tries++)
			sched_yield();
		if (r != OK)
			fail("POOLSENDNB to %d gave %d\n", m.m_source, r);
	}
}

static void
server(void)
{
	pthread_t t;
	message m;
	int i, st;

	if (_minix_ipcvecs.pool_receive == NULL) {
		fail("the kernel has no receive pool\n");
		report("done\n");
	}
	for (i = 0; i < POOL_THREADS && _minix_ipcvecs.pool_receive != NULL;
	    i++) {
		if (pthread_create(&t, NULL, pool_thread, NULL) != 0)
			fail("pthread_create\n");
	}
	for (;;) {
		if (sef_receive_status(ANY, &m, &st) != OK)
			continue;
		if (m.m_type != PT_REQ)
			continue;
		m.m_type = PT_REPLY;
		m.m_u32.data[0] = sef_self();
		(void)ipc_sendnb(m.m_source, &m);
	}
}

static endpoint_t workers[16];
static int counts[16], nworkers;

static void
count_reply(const message *m, endpoint_t srv, const char *how)
{
	endpoint_t w;
	int i;

	if (m->m_source != srv) {
		fail("%s: a reply from %d, not from the server %d\n", how,
		    m->m_source, srv);
		return;
	}
	if (m->m_type != PT_REPLY) {
		fail("%s: a reply of type %d\n", how, m->m_type);
		return;
	}
	w = (endpoint_t)m->m_u32.data[0];
	if (w == srv) {
		fail("%s: the leader did the request, not a pool thread\n",
		    how);
		return;
	}
	for (i = 0; i < nworkers && workers[i] != w; i++)
		;
	if (i == nworkers && nworkers < 16)
		workers[nworkers++] = w;
	if (i < 16)
		counts[i]++;
}

static void
client(const char *label)
{
	endpoint_t srv;
	message m;
	int i, r, st;

	if ((r = ds_retrieve_label_endpt(label, &srv)) != OK) {
		fail("no endpoint for %s: %d\n", label, r);
		return;
	}

	for (i = 0; i < ROUNDS; i++) {
		memset(&m, 0, sizeof(m));
		m.m_type = PT_REQ;
		if ((r = ipc_sendrec(srv, &m)) != OK) {
			fail("SENDREC gave %d\n", r);
			return;
		}
		count_reply(&m, srv, "SENDREC");
	}

	for (i = 0; i < ROUNDS; i++) {
		memset(&m, 0, sizeof(m));
		m.m_type = PT_REQ;
		if ((r = asynsend3(srv, &m, AMF_REQUEST)) != OK) {
			fail("SENDA gave %d\n", r);
			return;
		}
		if ((r = sef_receive_status(srv, &m, &st)) != OK) {
			fail("receive gave %d\n", r);
			return;
		}
		count_reply(&m, srv, "SENDA");
	}

	for (i = 0; i < nworkers; i++)
		report("thread %d: %d requests\n", workers[i], counts[i]);
	if (nworkers == 0)
		fail("no reply from a pool thread\n");
}

int
main(int argc, char **argv)
{
	message m;
	int st;

	sef_startup();
	if (argc < 3 || (out = fopen(argv[2], "w")) == NULL)
		return 1;

	if (strcmp(argv[1], "server") == 0)
		server();
	else if (argc > 3)
		client(argv[3]);
	else
		fail("usage: pool_drv server|client OUT [LABEL]\n");

	report("done\n");
	for (;;)
		sef_receive_status(ANY, &m, &st);
}
