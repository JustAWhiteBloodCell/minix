/*
 * Check that a SENDREC ends for the kernel when an asynchronous message is its
 * reply: the next SENDNB or SEND of the process is not a request.
 *
 * Root cause of the issue: mini_senda() gave the reply to the process that waited in
 * SENDREC, but did not clear its flag MF_REPLY_PEND, and SENDNB, SEND and POOLSENDNB
 * did not clear the flag of an earlier call. The kernel then took the next message of
 * the process as the start of a SENDREC. A thread of VFS sends its replies with
 * POOLSENDNB: the kernel did not give such a "request" to a process that waited for a
 * reply (ENOTREADY). VFS lost the reply, and the process waited forever (posix
 * test 76: "VFS: 6 couldn't send reply 0 to ...: -201").
 *
 * The program is two services. "svc_replyflag_c" does a SENDREC to
 * "svc_replyflag_s", which replies with ipc_senda(). Then the client sends one
 * message with SENDNB and one with SEND. The server examines the call type in the
 * IPC status of each message, and writes "ok" or its failures to the file of its
 * argument. Then the services wait until RS stops them.
 */
#include <minix/drivers.h>
#include <minix/ds.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define ROUNDS		100
#define T_REQUEST	0x7711
#define T_REPLY		0x7712
#define T_SENDNB	0x7713
#define T_SEND		0x7714

static asynmsg_t table[1];

static int
sef_cb_init(int type, sef_init_info_t *info)
{

	return OK;
}

static void
idle(void)
{
	message m;
	int status;

	for (;;)
		sef_receive_status(ANY, &m, &status);
}

/* Receive a message of the given type and return the call type of its sender. */
static int
get(int type, endpoint_t *from)
{
	message m;
	int status;

	do {
		if (sef_receive_status(ANY, &m, &status) != OK)
			panic("receive failed");
	} while (m.m_type != type);
	*from = m.m_source;
	return IPC_STATUS_CALL(status);
}

static void
server(const char *path)
{
	endpoint_t from;
	char text[200];
	int i, fd, call, bad_nb = 0, bad_send = 0;

	for (i = 0; i < ROUNDS; i++) {
		if ((call = get(T_REQUEST, &from)) != SENDREC)
			panic("the request has call type %d", call);
		/* The client waits for the reply: the kernel gives it at once. */
		memset(table, 0, sizeof(table));
		table[0].dst = from;
		table[0].msg.m_type = T_REPLY;
		table[0].flags = AMF_VALID;
		if (ipc_senda(table, 1) != OK)
			panic("ipc_senda failed");
		if (get(T_SENDNB, &from) != SENDNB)
			bad_nb++;
		if (get(T_SEND, &from) != SEND)
			bad_send++;
	}
	if (bad_nb == 0 && bad_send == 0)
		strcpy(text, "ok\n");
	else
		snprintf(text, sizeof(text), "FAIL: after an asynchronous reply, "
		    "%d of %d SENDNB and %d of %d SEND have a different call type\n",
		    bad_nb, ROUNDS, bad_send, ROUNDS);
	if ((fd = open(path, O_WRONLY | O_TRUNC)) >= 0) {
		write(fd, text, strlen(text));
		close(fd);
	}
}

static void
client(void)
{
	message m;
	endpoint_t srv;
	int i, r;

	while (ds_retrieve_label_endpt("svc_replyflag_s", &srv) != OK)
		sleep(1);
	for (i = 0; i < ROUNDS; i++) {
		memset(&m, 0, sizeof(m));
		m.m_type = T_REQUEST;
		if ((r = ipc_sendrec(srv, &m)) != OK || m.m_type != T_REPLY)
			panic("ipc_sendrec: %d, type 0x%x", r, m.m_type);
		m.m_type = T_SENDNB;
		while ((r = ipc_sendnb(srv, &m)) == ENOTREADY)
			;
		if (r != OK)
			panic("ipc_sendnb: %d", r);

		m.m_type = T_SEND;
		if ((r = ipc_send(srv, &m)) != OK)
			panic("ipc_send: %d", r);
	}
}

int
main(int argc, char **argv)
{

	sef_setcb_init_fresh(sef_cb_init);
	sef_startup();
	if (argc >= 3 && strcmp(argv[1], "s") == 0)
		server(argv[2]);
	else
		client();
	idle();
	return 0;
}
