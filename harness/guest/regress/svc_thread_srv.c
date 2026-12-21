/*
 * A test service for POSIX threads in a system service. A driver host
 * (docs/device-model.md) runs the kernel threads, taskqueues, callouts and
 * interrupt threads of FreeBSD drivers as POSIX threads. Each thread is a
 * slot of its own with its own endpoint (docs/kernel-threads.md).
 *
 * Root cause of the failure: PM refused PM_THREAD_CREATE from a system
 * service (EPERM), and the kernel gave a slot that sys_fork() makes for a
 * system service no privilege structure. A thread of a service must get a
 * privilege structure of its own, with the privileges of the leader, so
 * that it can make kernel calls, send to the services that the leader can
 * send to, get its own notifications, and use the grants of the leader.
 *
 * The service starts NTHREADS threads one after the other. Each thread
 * checks:
 *   - its own endpoint (sys_whoami()),
 *   - a kernel call (sys_times through getuptime()),
 *   - a request to DS and its reply (ds_retrieve_u32()),
 *   - its own alarm notification from CLOCK (sys_setalarm()),
 *   - a grant from the leader to the leader: the thread copies with it,
 *   - a grant that the thread makes: the leader copies with it,
 *   - write(2) to VFS,
 *   - a notification from the leader (the process and its threads can
 *     send to each other).
 * The service writes "ok" or the failures to the file that its first
 * argument gives. Then it waits until RS stops it.
 */
#include <minix/drivers.h>
#include <minix/ds.h>
#include <minix/safecopies.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define NTHREADS	16
#define DS_KEY		"svc_thread_srv.key"
#define DS_VALUE	0x5eed1234

static char result[1024];
static int out_fd = -1;
static endpoint_t leader_ep;

static char leader_buf[32] = "data of the leader";
static cp_grant_id_t leader_gid;

struct targ {
	int		index;
	volatile endpoint_t ep;
	char		buf[32];
	cp_grant_id_t	gid;
	int		gid_ok;
};

static void fail(const char *fmt, int index, int value)
{
	size_t n = strlen(result);

	snprintf(result + n, sizeof(result) - n, "FAIL thread %d: ", index);
	n = strlen(result);
	snprintf(result + n, sizeof(result) - n, fmt, value);
	n = strlen(result);
	snprintf(result + n, sizeof(result) - n, "\n");
}

static void *thread_main(void *arg)
{
	struct targ *t = arg;
	clock_t ticks, realtime;
	time_t boottime;
	u32_t value;
	endpoint_t ep = NONE;
	message m;
	char buf[32], name[PROC_NAME_LEN];
	int r, status, priv_flags, init_flags;

	if ((r = sys_whoami(&ep, name, sizeof(name), &priv_flags,
	    &init_flags)) != OK)
		fail("the kernel call sys_whoami gives %d", t->index, r);

	if ((r = getuptime(&ticks, &realtime, &boottime)) != OK)
		fail("the kernel call sys_times gives %d", t->index, r);

	value = 0;
	if ((r = ds_retrieve_u32(DS_KEY, &value)) != OK)
		fail("ds_retrieve_u32 gives %d", t->index, r);
	else if (value != DS_VALUE)
		fail("ds_retrieve_u32 gives the value 0x%x", t->index, value);

	if ((r = sys_setalarm(sys_hz() / 50 + 1, 0)) != OK)
		fail("sys_setalarm gives %d", t->index, r);
	else if ((r = ipc_receive(CLOCK, &m, &status)) != OK)
		fail("the receive of the alarm gives %d", t->index, r);
	else if (!is_ipc_notify(status) || m.m_source != CLOCK)
		fail("the alarm message has the type %d", t->index, m.m_type);

	memset(buf, 0, sizeof(buf));
	if ((r = sys_safecopyfrom(leader_ep, leader_gid, 0, (vir_bytes)buf,
	    sizeof(buf))) != OK)
		fail("the copy with the grant of the leader gives %d",
		    t->index, r);
	else if (strcmp(buf, leader_buf) != 0)
		fail("the copy with the grant of the leader gives other "
		    "data (%d)", t->index, buf[0]);

	snprintf(t->buf, sizeof(t->buf), "data of thread %d", t->index);
	t->gid = cpf_grant_direct(leader_ep, (vir_bytes)t->buf,
	    sizeof(t->buf), CPF_READ);
	t->gid_ok = GRANT_VALID(t->gid);
	if (!t->gid_ok)
		fail("cpf_grant_direct gives errno %d", t->index, errno);

	if (write(out_fd, "", 0) != 0)
		fail("write(2) gives errno %d", t->index, errno);

	/* Tell the leader the endpoint, and wait for its notification. The
	 * leader reads the grant when it sees the endpoint.
	 */
	__sync_synchronize();
	t->ep = ep;
	if ((r = ipc_receive(leader_ep, &m, &status)) != OK)
		fail("the receive of the notification gives %d", t->index, r);
	else if (!is_ipc_notify(status))
		fail("the message of the leader has the type %d", t->index,
		    m.m_type);

	return NULL;
}

static int sef_cb_init(int type, sef_init_info_t *info)
{
	return OK;
}

int main(int argc, char **argv)
{
	struct targ targs[NTHREADS];
	pthread_t tid;
	message m;
	char buf[32], expect[32];
	int i, r, status;

	sef_setcb_init_fresh(sef_cb_init);
	sef_startup();

	if (argc < 2 || (out_fd = open(argv[1], O_WRONLY | O_TRUNC)) < 0)
		return 1;

	leader_ep = sef_self();
	if ((r = ds_publish_u32(DS_KEY, DS_VALUE, DSF_OVERWRITE)) != OK)
		fail("ds_publish_u32 gives %d", -1, r);
	leader_gid = cpf_grant_direct(leader_ep, (vir_bytes)leader_buf,
	    sizeof(leader_buf), CPF_READ);

	for (i = 0; i < NTHREADS; i++) {
		memset(&targs[i], 0, sizeof(targs[i]));
		targs[i].index = i;
		targs[i].ep = NONE;
		if ((r = pthread_create(&tid, NULL, thread_main,
		    &targs[i])) != 0) {
			fail("pthread_create gives %d", i, r);
			continue;
		}
		while (targs[i].ep == NONE)
			sched_yield();
		/* The thread waits for the notification: its endpoint is
		 * valid until it exits.
		 */
		if (targs[i].gid_ok) {
			memset(buf, 0, sizeof(buf));
			snprintf(expect, sizeof(expect), "data of thread %d",
			    i);
			if ((r = sys_safecopyfrom(targs[i].ep, targs[i].gid, 0,
			    (vir_bytes)buf, sizeof(buf))) != OK)
				fail("the leader copy with the grant of the "
				    "thread gives %d", i, r);
			else if (strcmp(buf, expect) != 0)
				fail("the leader copy with the grant of the "
				    "thread gives other data (%d)", i, buf[0]);
			cpf_revoke(targs[i].gid);
		}
		if ((r = ipc_notify(targs[i].ep)) != OK)
			fail("the notification to the thread gives %d", i, r);
		if ((r = pthread_join(tid, NULL)) != 0) {
			fail("pthread_join gives %d", i, r);
			continue;
		}
		if (targs[i].ep == leader_ep)
			fail("the thread has the endpoint of the leader (%d)",
			    i, targs[i].ep);
	}

	if (result[0] == '\0')
		strcpy(result, "ok\n");
	write(out_fd, result, strlen(result));
	close(out_fd);

	for (;;)
		sef_receive_status(ANY, &m, &status);
}
