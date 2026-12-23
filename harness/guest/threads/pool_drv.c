/*
 * Check the receive pool of a system service (docs/service-threads.md):
 * threads of a service take the requests that other processes send to the
 * leader of the service, and reply as the leader. pool.sh starts one
 * server and two clients.
 *
 * Server: pool_drv server OUT. The leader makes a thread for each CPU. The
 * threads receive with POOLRECV, and reply and receive the next request in
 * one call (POOLREPLYREC), as VFS does: thus a thread waits again before
 * the client can send its next request. The leader receives with RECEIVE;
 * it answers a request too, but marks the reply.
 *
 * While the threads wait, the leader also calls VFS (LEADER_IPC): the
 * reply of VFS must come to the leader. A thread that gets a message that
 * is not a request reports it, and the leader writes "leader: VFS calls
 * done" when it has its replies. Root cause of an issue: the kernel gave
 * the reply of a VFS thread to a waiting pool thread. pool_pick() compared
 * the endpoint that the leader waited for (VFS) with the endpoint of the
 * sending thread of VFS, not with the source of the message (the VFS
 * leader). The pool thread dropped the reply, and the leader waited
 * forever.
 *
 * Client: pool_drv client OUT LABEL. It sends ROUNDS requests with SENDREC
 * and ROUNDS requests with SENDA to the server LABEL, and checks each
 * reply: it comes from the endpoint of the server, and a thread of the
 * pool (not the leader) did the work. On a node with more than one CPU,
 * SCHED puts the pool threads on different CPUs (check_cpus()), and the
 * kernel gives a request to the thread on the CPU of the client: pool.sh runs
 * the two clients on different CPUs, and each client checks that a thread on
 * its CPU did most of its requests. It writes the count of requests of each
 * thread, then "done".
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
#include <sys/lwpctl.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#define MAX_THREADS	16
#define ROUNDS		2000
#define VFS_CALLS	200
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

/*
 * Send the reply 'm' to 'dst' and receive the next message into 'm'. After
 * SENDA, the client can still be on its way to its receive: then the send
 * is not ready yet.
 */
static int
reply_and_receive(endpoint_t dst, message *m, int *st)
{
	int r, tries;

	for (tries = 0; (r = _ipc_pool_replyrec(dst, m, st)) == ENOTREADY &&
	    tries < 100000; tries++)
		sched_yield();
	if (r != OK) {
		fail("POOLREPLYREC to %d gave %d\n", dst, r);
		r = _ipc_pool_receive(ANY, m, st);
	}
	return r;
}

/* The CPU on which each thread starts, plus 1. */
static volatile int start_cpu[MAX_THREADS];

/*
 * Check that each CPU has a thread. The scheduler can move a busy thread later,
 * thus the requests of the clients do not always show a wrong start.
 */
static void
check_cpus(int n)
{
	int i, tries, used[MAX_THREADS] = { 0 };

	for (i = 0; i < n; i++) {
		for (tries = 0; start_cpu[i] == 0 && tries < 1000; tries++)
			usleep(1000);
		if (start_cpu[i] == 0)
			fail("thread %d did not start\n", i);
		else if (start_cpu[i] <= MAX_THREADS)
			used[start_cpu[i] - 1]++;
	}
	for (i = 0; i < n; i++)
		if (used[i] != 1)
			fail("%d of %d threads start on CPU %d\n", used[i], n,
			    i);
}

static void *
pool_thread(void *arg)
{
	struct lwpctl *lc;
	message m;
	int r, st;

	if (_lwp_ctl(LWPCTL_FEATURE_CURCPU, &lc) != 0)
		lc = NULL;
	start_cpu[(intptr_t)arg] = lc != NULL ? (int)lc->lc_curcpu + 1 : -1;
	r = _ipc_pool_receive(ANY, &m, &st);
	for (;;) {
		if (r != OK) {
			fail("POOLRECV gave %d\n", r);
			return NULL;
		}
		if (m.m_type != PT_REQ) {
			/* Other messages to the leader (from RS) can come to
			 * a thread; a reply of VFS to the leader must not.
			 */
			if (m.m_source == VFS_PROC_NR)
				fail("a pool thread got the reply of VFS to "
				    "the leader\n");
			r = _ipc_pool_receive(ANY, &m, &st);
			continue;
		}
		m.m_type = PT_REPLY;
		m.m_u32.data[0] = _lwp_self();
		m.m_u32.data[1] = lc != NULL ? lc->lc_curcpu : -1;
		r = reply_and_receive(m.m_source, &m, &st);
	}
}

static void
server(void)
{
	struct stat sb;
	pthread_t t;
	message m;
	endpoint_t src;
	long ncpu, cpus;
	int i, r, st, tries;

	if (_minix_ipcvecs.pool_receive == NULL) {
		fail("the kernel has no receive pool\n");
		report("done\n");
	}
	cpus = ncpu = sysconf(_SC_NPROCESSORS_ONLN);
	if (ncpu < 2)
		ncpu = 2;
	if (ncpu > MAX_THREADS)
		ncpu = MAX_THREADS;
	for (i = 0; i < ncpu && _minix_ipcvecs.pool_receive != NULL; i++) {
		if (pthread_create(&t, NULL, pool_thread,
		    (void *)(intptr_t)i) != 0)
			fail("pthread_create\n");
	}
	if (cpus > 1 && cpus <= MAX_THREADS)
		check_cpus(cpus);
	/* The threads are in POOLRECV soon: give them the CPUs. */
	for (i = 0; i < 1000; i++)
		sched_yield();
	for (i = 0; i < VFS_CALLS; i++)
		if (fstat(fileno(out), &sb) != 0)
			fail("fstat: %d\n", errno);
	report("leader: VFS calls done\n");
	for (;;) {
		if (sef_receive_status(ANY, &m, &st) != OK)
			continue;
		if (m.m_type != PT_REQ)
			continue;
		src = m.m_source;
		m.m_type = PT_REPLY;
		m.m_u32.data[0] = sef_self();
		for (tries = 0; (r = ipc_sendnb(src, &m)) == ENOTREADY &&
		    tries < 100000; tries++)
			sched_yield();
		if (r != OK)
			fail("leader: send to %d gave %d\n", src, r);
	}
}

static endpoint_t workers[16];
static int counts[16], nworkers;
static struct lwpctl *self_lc;
static int same_cpu, replies;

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
	replies++;
	if (self_lc != NULL && (int)m->m_u32.data[1] == (int)self_lc->lc_curcpu)
		same_cpu++;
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
client(const char *label, int ncpu)
{
	endpoint_t srv;
	message m;
	int i, r, st;

	if (_lwp_ctl(LWPCTL_FEATURE_CURCPU, &self_lc) != 0)
		self_lc = NULL;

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
	report("CPU %d: %d of %d requests on a thread of this CPU\n",
	    self_lc != NULL ? (int)self_lc->lc_curcpu : -1, same_cpu, replies);
	if (ncpu > 1 && same_cpu * 10 < replies * 9)
		fail("only %d of %d requests ran on a pool thread on the CPU "
		    "of the client\n", same_cpu, replies);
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
	else if (argc > 4)
		client(argv[3], atoi(argv[4]));
	else
		fail("usage: pool_drv server OUT | client OUT LABEL NCPU\n");

	report("done\n");
	for (;;)
		sef_receive_status(ANY, &m, &st);
}
