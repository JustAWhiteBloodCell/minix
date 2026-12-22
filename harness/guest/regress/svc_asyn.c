/*
 * Check that the kernel reads and writes the entries of a table of
 * asynchronous messages (ipc_senda()) in the order of the protocol, when the
 * sender runs on a different CPU:
 * - The kernel reads the flags of an entry before its message. If the flags
 *   tell that the entry is valid, the kernel must deliver the message that
 *   the sender wrote before the flags.
 * - The kernel writes the flags of an entry last, and does not write the
 *   message. When the sender sees AMF_DONE, the entry is free.
 *
 * Root cause of the issue: the kernel copied the full entry (flags, result
 * and message) in one copy (phys_copy(), "rep movsq"), from the table and
 * back to the table. The loads and stores of a fast-string operation are not
 * in order. Thus the kernel could read the new flags of an entry with the
 * old message, or write the old message after the sender had put a new
 * message in the entry. Then the receiver got an old message two times and
 * never got the new message. For example, VFS got the reply of a character
 * driver for one thread two times, and a different thread waited forever for
 * its reply.
 *
 * The program is two services. "svc_asyn_snd" (on CPU 1) sends NMSGS
 * messages, or those that it can send in MAX_SECS seconds, one at a time, from
 * entry 0 of its own table. It waits until the
 * kernel sets AMF_DONE, puts a pattern in the message of the entry, and then
 * examines the pattern for a short time: the kernel must not change it.
 * "svc_asyn_rcv" (on CPU 2) receives the messages, and does some work
 * between two receives: thus the kernel usually delivers a message when the
 * receiver receives, on CPU 2, while the sender runs on CPU 1. The receiver
 * checks that each message comes one time, in order, and that no message
 * has the pattern.
 *
 * The time in which the kernel can be in conflict with the sender is short:
 * the check finds the write after AMF_DONE in approximately one of two runs
 * without the fix. The svc_vfsprio check finds the read of an old message:
 * without the fix, a thread of svc_vfsprio waits forever for a reply.
 *
 * The two services wait for each other for each message. On a busy host, the
 * virtual CPUs of both wait for a CPU of the host, and the messages take some
 * times longer: MAX_SECS keeps the check in the time limit of the harness.
 *
 * Each service writes "ok" or its failures to the file of its argument.
 * Then the services wait until RS stops them.
 */
#include <minix/drivers.h>
#include <minix/ds.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define NMSGS		400000
#define MAX_SECS	25
#define CHECK_LOOPS	20
#define WORK_LOOPS	10000
#define T_DATA		0x7701
#define T_DONE		0x7703
#define PATTERN		0x5a

static unsigned char seen[NMSGS];
static volatile asynmsg_t table[1];

static int sef_cb_init(int type, sef_init_info_t *info)
{
	return OK;
}

static void idle(void)
{
	message m;
	int status;

	for (;;)
		sef_receive_status(ANY, &m, &status);
}

static void result(const char *path, const char *text)
{
	int fd;

	if ((fd = open(path, O_WRONLY | O_TRUNC)) >= 0) {
		write(fd, text, strlen(text));
		close(fd);
	}
}

static void receiver(const char *path)
{
	message m;
	char text[200];
	unsigned int count = 0, dup = 0, lost = 0, order = 0, other = 0;
	unsigned int next = 0, seq, sent;
	volatile unsigned int work;
	int status, i;

	for (;;) {
		if (sef_receive_status(ANY, &m, &status) != OK)
			continue;
		if (m.m_type == T_DONE)
			break;
		if (m.m_type != T_DATA) {
			other++;	/* for example the pattern */
			continue;
		}
		seq = m.m_u32.data[0];
		if (seq >= NMSGS)
			continue;
		count++;
		if (seen[seq]++)
			dup++;
		if (seq != next)
			order++;
		next = seq + 1;
		for (work = 0; work < WORK_LOOPS; work++)
			;
	}
	sent = m.m_u32.data[0];
	for (i = 0; i < (int)sent; i++)
		if (!seen[i])
			lost++;
	if (sent > 0 && dup == 0 && lost == 0 && order == 0 && other == 0)
		strcpy(text, "ok\n");
	else
		snprintf(text, sizeof(text), "FAIL: receiver: %u of %u messages, %u "
		    "duplicates, %u lost, %u out of order, %u other\n", count,
		    sent, dup, lost, order, other);
	result(path, text);
}

/* Send message 'm' from entry 0 of the table, and wait until it is done. */
static void send_one(endpoint_t dst, message *m)
{
	int r;

	table[0].dst = dst;
	memcpy((void *)&table[0].msg, m, sizeof(*m));
	__sync_synchronize();
	table[0].flags = AMF_VALID | AMF_NOREPLY;
	if ((r = ipc_senda((asynmsg_t *)table, 1)) != OK)
		panic("ipc_senda failed: %d", r);
	while (!(table[0].flags & AMF_DONE))
		;
	if (table[0].result != OK)
		panic("message not delivered: %d", table[0].result);
}

static void sender(const char *path)
{
	message m;
	endpoint_t rcv;
	unsigned int seq, changed = 0;
	unsigned char *p;
	char text[200];
	time_t end;
	int i, j;

	while (ds_retrieve_label_endpt("svc_asyn_rcv", &rcv) != OK)
		sleep(1);
	p = (unsigned char *)&table[0].msg;
	end = time(NULL) + MAX_SECS;
	for (seq = 0; seq < NMSGS; seq++) {
		/* time() is a call to a service: do not make it each time. */
		if (seq % 1000 == 999 && time(NULL) >= end)
			break;
		memset(&m, 0, sizeof(m));
		m.m_type = T_DATA;
		m.m_u32.data[0] = seq;
		send_one(rcv, &m);

		/* The entry is done: it belongs to the sender again. */
		memset(p, PATTERN, sizeof(message));
		for (i = 0; i < CHECK_LOOPS; i++) {
			for (j = 0; j < (int)sizeof(message); j++)
				if (((volatile unsigned char *)p)[j] != PATTERN)
					break;
			if (j < (int)sizeof(message)) {
				changed++;
				break;
			}
		}
	}
	memset(&m, 0, sizeof(m));
	m.m_type = T_DONE;
	m.m_u32.data[0] = seq;
	send_one(rcv, &m);
	if (changed == 0)
		strcpy(text, "ok\n");
	else
		snprintf(text, sizeof(text), "FAIL: sender: the kernel changed "
		    "the message of a done entry %u times\n", changed);
	result(path, text);
}

int main(int argc, char **argv)
{
	sef_setcb_init_fresh(sef_cb_init);
	sef_startup();

	if (argc >= 3 && strcmp(argv[1], "rcv") == 0)
		receiver(argv[2]);
	else if (argc >= 3 && strcmp(argv[1], "snd") == 0)
		sender(argv[2]);
	idle();
	return 0;
}
