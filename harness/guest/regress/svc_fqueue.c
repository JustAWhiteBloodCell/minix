/*
 * A test service: a new thread of a service must not receive the messages
 * that wait for the leader.
 *
 * Root cause of the failure: sys_fork() copies the whole process structure
 * of the parent to the child, also the queue of the processes that wait to
 * send to the parent (p_caller_q). A thread that PM makes for a service
 * while a process waits to send to the service thus started with that
 * queue as its own. A receive of the thread then took the message that was
 * for the leader, and the leader also received it: the service got the
 * message two times (VFS got one write(2) of init two times, and stopped
 * with "process has two calls").
 *
 * Thread A sends a message to the leader while the leader does not receive.
 * When A waits in the queue of the leader, the leader makes thread B. B
 * sets an alarm and receives from any source: the first message must be
 * the notification of the alarm. Then the leader must receive the message
 * of A one time: a second receive also gets only its alarm. The service writes "ok" or the failures to the
 * file that its first argument gives, and waits until RS stops it.
 */
#include <minix/drivers.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define MSG_TYPE	0x5eed

static char result[512];
static endpoint_t leader_ep;
static volatile endpoint_t a_ep = NONE;
static volatile int b_r = 1, b_source = NONE;

/*
 * Set an alarm and receive from any source. Give the result of the receive
 * and the source of the first message.
 */
static int receive_first(endpoint_t *source)
{
	message m;
	int r, status;

	if ((r = sys_setalarm(sys_hz() / 10 + 1, 0)) != OK)
		return r;
	m.m_source = NONE;
	r = ipc_receive(ANY, &m, &status);
	*source = m.m_source;
	return r;
}

static void fail(const char *fmt, int value)
{
	size_t n = strlen(result);

	snprintf(result + n, sizeof(result) - n, "FAIL: ");
	n = strlen(result);
	snprintf(result + n, sizeof(result) - n, fmt, value);
	n = strlen(result);
	snprintf(result + n, sizeof(result) - n, "\n");
}

/* Thread A: send a message to the leader. */
static void *thread_a(void *arg)
{
	endpoint_t ep;
	char name[PROC_NAME_LEN];
	message m;
	int r, flags, iflags;

	(void)arg;
	if ((r = sys_whoami(&ep, name, sizeof(name), &flags, &iflags)) != OK)
		return NULL;
	a_ep = ep;
	memset(&m, 0, sizeof(m));
	m.m_type = MSG_TYPE;
	if ((r = ipc_send(leader_ep, &m)) != OK)
		fail("the send of thread A gives %d", r);
	return NULL;
}

/* Thread B: the first message must be its alarm. */
static void *thread_b(void *arg)
{
	endpoint_t source;

	(void)arg;
	b_r = receive_first(&source);
	b_source = source;
	return NULL;
}

static int sef_cb_init(int type, sef_init_info_t *info)
{
	return OK;
}

int main(int argc, char **argv)
{
	pthread_t ta, tb;
	endpoint_t source;
	message m;
	int fd, r, status;

	sef_setcb_init_fresh(sef_cb_init);
	sef_startup();
	if (argc < 2 || (fd = open(argv[1], O_WRONLY | O_TRUNC)) < 0)
		return 1;
	leader_ep = sef_self();

	if ((r = pthread_create(&ta, NULL, thread_a, NULL)) != 0) {
		fail("pthread_create of A gives %d", r);
		goto out;
	}
	while (a_ep == NONE)
		sched_yield();
	/* Give A the time to send: A then waits in the queue of the leader. */
	micro_delay(100000);

	if ((r = pthread_create(&tb, NULL, thread_b, NULL)) != 0) {
		fail("pthread_create of B gives %d", r);
		goto out;
	}
	if ((r = pthread_join(tb, NULL)) != 0)
		fail("pthread_join of B gives %d", r);
	if (b_r != OK)
		fail("the receive of thread B gives %d", b_r);
	else if (b_source == a_ep)
		fail("the message of thread A for the leader came to the new "
		    "thread B (A is %d)", a_ep);
	else if (b_source != CLOCK)
		fail("thread B received a message from %d", b_source);

	if ((r = ipc_receive(a_ep, &m, &status)) != OK)
		fail("the receive of the message of A gives %d", r);
	else if (m.m_type != MSG_TYPE)
		fail("the message of A has the type %d", m.m_type);
	if ((r = pthread_join(ta, NULL)) != 0)
		fail("pthread_join of A gives %d", r);

	/* The message of A must not come again. */
	if ((r = receive_first(&source)) != OK)
		fail("the second receive of the leader gives %d", r);
	else if (source == a_ep)
		fail("the leader received the message of A again (A is %d)",
		    a_ep);

out:
	if (result[0] == '\0')
		strcpy(result, "ok\n");
	write(fd, result, strlen(result));
	close(fd);
	for (;;)
		sef_receive_status(ANY, &m, &status);
}
