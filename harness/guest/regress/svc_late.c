/*
 * Check that a thread of a service can send to a service that starts after the
 * thread.
 *
 * 'svc_late thread FILE' starts a thread, writes "ready" to FILE and waits.
 * 'svc_late server' then starts, and answers each request. The thread finds the
 * server with DS, sends a request to it, and writes "ok" or a "FAIL:" line.
 *
 * Root cause of the failure: when a service starts, RS gives the kernel the send
 * mask of the service, and the kernel sets the bits of the other direction. RS
 * does not know the threads of the services: the kernel cleared the bits of the
 * threads, and a request of a thread got ECALLDENIED. For example, the threads of
 * a file server could not use a disk driver that started later.
 */
#include <minix/drivers.h>
#include <minix/ds.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define SERVER		"svc_late_server"
#define REQUEST		0x4000	/* a message type that no service uses */
#define TRIES		100	/* wait at most 10 s for the server */

static int out;

static void
say(const char *text)
{

	(void)write(out, text, strlen(text));
}

static void *
sender(void *arg)
{
	char line[80];
	endpoint_t server;
	message m;
	int i, r;

	say("ready\n");
	for (i = 0; i < TRIES; i++) {
		if (ds_retrieve_label_endpt(SERVER, &server) == OK)
			break;
		usleep(100000);
	}
	if (i == TRIES) {
		say("FAIL: the server did not start\n");
		return NULL;
	}
	memset(&m, 0, sizeof(m));
	m.m_type = REQUEST;
	if ((r = ipc_sendrec(server, &m)) != OK || m.m_type != REQUEST + 1) {
		snprintf(line, sizeof(line), "FAIL: request of the thread: result "
		    "%d, type 0x%x\n", r, m.m_type);
		say(line);
	} else
		say("ok: a thread sent a request to a service that started later\n");
	return NULL;
}

static int
init(int type, sef_init_info_t *info)
{

	return OK;
}

int
main(int argc, char **argv)
{
	pthread_t tid;
	message m;
	int ipc_status;

	sef_setcb_init_fresh(init);
	sef_startup();
	if (argc > 2 && strcmp(argv[1], "thread") == 0) {
		if ((out = open(argv[2], O_WRONLY | O_TRUNC)) < 0)
			return 1;
		if (pthread_create(&tid, NULL, sender, NULL) != 0)
			say("FAIL: pthread_create\n");
	}
	for (;;) {
		if (sef_receive_status(ANY, &m, &ipc_status) != OK)
			continue;
		if (m.m_type == REQUEST) {
			m.m_type = REQUEST + 1;
			(void)ipc_sendnb(m.m_source, &m);
		}
	}
}
