/*
 * Check that a server can delay the stop of a process until the process has the
 * reply of its call (SYS_RUNCTL with RC_DELAY_REPLY).
 *
 * 'svc_stopcall server FILE' receives requests, and 'svc_stopcall client FILE'
 * sends them. Before the server replies to a request, it stops the client:
 *   1. with RC_DELAY only: the kernel stops the client at once. The server
 *      resumes it.
 *   2. with RC_DELAY_REPLY too: the kernel gives EBUSY and does not stop the
 *      client. The client runs after the reply.
 * The server also stops the client while the client does not wait for a reply:
 *   3. with RC_DELAY_REPLY: the kernel stops the client at once.
 *      This also shows that the delay of 2 ended: until then each stop with
 *      RC_DELAY gives EBUSY.
 * They write "ok" or "FAIL:" lines to FILE.
 *
 * Root cause of the issue: a server with threads (PM, docs/pm-threads.md) can
 * have a call of a process that no thread has handled yet. The kernel delayed a
 * stop only while the process sent its message, thus PM made a signal frame for
 * the process, and then handled the call: a sigsuspend(2) then waited for a
 * signal that had come already.
 */
#include <minix/drivers.h>
#include <minix/ds.h>
#include <minix/syslib.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define SERVER		"svc_stop_srv"
#define REQUEST		0x4000	/* a message type that no service uses */
#define TRIES		50	/* wait at most 5 s for the server */

static int out;

static void
say(const char *text)
{

	(void)write(out, text, strlen(text));
}

static void
expect(const char *what, int r, int expected)
{
	char line[120];

	if (r == expected)
		return;
	snprintf(line, sizeof(line), "FAIL: %s gives %d, not %d\n", what, r,
	    expected);
	say(line);
}

static int
init(int type, sef_init_info_t *info)
{

	return OK;
}

static void
client(void)
{
	endpoint_t server;
	message m;
	char line[80];
	int i, r;

	for (i = 0; i < TRIES; i++) {
		if (ds_retrieve_label_endpt(SERVER, &server) == OK)
			break;
		usleep(100000);
	}
	if (i == TRIES) {
		say("FAIL: the server did not start\n");
		return;
	}
	for (i = 1; i <= 3; i++) {
		memset(&m, 0, sizeof(m));
		m.m_type = REQUEST + i;
		r = ipc_sendrec(server, &m);
		if (r != OK || m.m_type != OK) {
			snprintf(line, sizeof(line),
			    "FAIL: request %d: result %d, type %d\n", i, r,
			    m.m_type);
			say(line);
			return;
		}
	}
	say("ok: the client ran after each reply\n");
}

int
main(int argc, char **argv)
{
	message m;
	endpoint_t from;
	int ipc_status, nr;

	sef_setcb_init_fresh(init);
	sef_startup();
	if (argc < 3 || (out = open(argv[2], O_WRONLY | O_APPEND)) < 0)
		return 1;
	if (strcmp(argv[1], "client") == 0)
		client();
	for (;;) {
		if (sef_receive_status(ANY, &m, &ipc_status) != OK)
			continue;
		nr = m.m_type - REQUEST;
		if (nr < 1 || nr > 3)
			continue;
		from = m.m_source;
		switch (nr) {
		case 1:
			expect("a stop with RC_DELAY", sys_delay_stop(from), OK);
			expect("the resume", sys_resume(from), OK);
			break;
		case 2:
			expect("a stop with RC_DELAY_REPLY during a call",
			    sys_delay_reply_stop(from), EBUSY);
			break;
		}
		m.m_type = OK;
		(void)ipc_sendnb(from, &m);
		if (nr == 3) {
			usleep(200000);	/* the client waits for a message */
			expect("a stop with RC_DELAY_REPLY without a call",
			    sys_delay_reply_stop(from), OK);
			expect("the resume", sys_resume(from), OK);
		}
	}
}
