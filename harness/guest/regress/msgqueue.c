/*
 * Check System V message queues: msgget(2), msgctl(2), msgsnd(2) and
 * msgrcv(2). The IPC server keeps the queues.
 */
#include <sys/ipc.h>
#include <sys/msg.h>
#include <sys/wait.h>

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct mbuf {
	long mtype;
	char mtext[64];
};

static int failures;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	if (!ok)
		failures++;
}

static int snd(int id, long type, const char *text, int flag)
{
	struct mbuf b;

	b.mtype = type;
	strlcpy(b.mtext, text, sizeof(b.mtext));
	return msgsnd(id, &b, strlen(text) + 1, flag);
}

/* Receive with 'type' and 'flag'; give the type of the message, or -1. */
static long rcv(int id, long type, int flag, char *text)
{
	struct mbuf b;

	if (msgrcv(id, &b, sizeof(b.mtext), type, flag) < 0)
		return -1;
	if (text != NULL)
		strcpy(text, b.mtext);
	return b.mtype;
}

static void on_alarm(int sig)
{
}

int
main(void)
{
	struct msqid_ds ds;
	struct sigaction sa;
	struct mbuf b;
	char text[64];
	pid_t pid;
	key_t key;
	int id, id2, status, r;

	id = msgget(IPC_PRIVATE, IPC_CREAT | 0600);
	check("msgget makes a queue", id >= 0);

	check("msgsnd and msgrcv",
	    snd(id, 5, "hello", 0) == 0 && rcv(id, 0, 0, text) == 5 &&
	    strcmp(text, "hello") == 0);

	snd(id, 3, "a", 0);
	snd(id, 1, "b", 0);
	snd(id, 2, "c", 0);
	check("a positive type takes the first message of that type",
	    rcv(id, 2, 0, text) == 2 && strcmp(text, "c") == 0);
	check("a negative type takes the lowest type",
	    rcv(id, -3, 0, NULL) == 1);
	check("type 0 takes the first message", rcv(id, 0, 0, NULL) == 3);
	check("IPC_NOWAIT on an empty queue gives ENOMSG",
	    rcv(id, 0, IPC_NOWAIT, NULL) == -1 && errno == ENOMSG);

	snd(id, 1, "a long message", 0);
	errno = 0;
	check("a message larger than the buffer gives E2BIG",
	    msgrcv(id, &b, 4, 0, 0) == -1 && errno == E2BIG);
	r = msgrcv(id, &b, 4, 0, MSG_NOERROR);
	check("MSG_NOERROR cuts the message", r == 4 &&
	    memcmp(b.mtext, "a lo", 4) == 0);

	check("IPC_STAT", msgctl(id, IPC_STAT, &ds) == 0 &&
	    ds.msg_qnum == 0 && ds.msg_qbytes > 0 &&
	    ds.msg_perm.uid == getuid());
	ds.msg_qbytes = 16;
	check("IPC_SET makes the queue smaller",
	    msgctl(id, IPC_SET, &ds) == 0);
	snd(id, 1, "0123456789", 0);
	check("a full queue with IPC_NOWAIT gives EAGAIN",
	    snd(id, 1, "0123456789", IPC_NOWAIT) == -1 && errno == EAGAIN);

	/* A sender that waits continues when a receiver makes space. */
	if ((pid = fork()) == 0)
		_exit(snd(id, 7, "late", 0) == 0 ? 0 : 1);
	usleep(200000);
	rcv(id, 0, 0, NULL);
	check("a sender that waits continues after a receive",
	    rcv(id, 7, 0, text) == 7 && strcmp(text, "late") == 0);
	waitpid(pid, &status, 0);

	/* A receiver that waits gets the message of another process. */
	if ((pid = fork()) == 0) {
		usleep(200000);
		_exit(snd(id, 9, "from child", 0) == 0 ? 0 : 1);
	}
	check("a receiver that waits gets a message from another process",
	    rcv(id, 9, 0, text) == 9 && strcmp(text, "from child") == 0);
	waitpid(pid, &status, 0);

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_alarm;
	sigaction(SIGALRM, &sa, NULL);
	alarm(1);
	check("a signal interrupts msgrcv with EINTR",
	    rcv(id, 0, 0, NULL) == -1 && errno == EINTR);

	/* IPC_RMID wakes a process that waits. */
	if ((pid = fork()) == 0)
		_exit(rcv(id, 0, 0, NULL) == -1 && errno == EIDRM ? 0 : 1);
	usleep(200000);
	check("IPC_RMID removes the queue", msgctl(id, IPC_RMID, NULL) == 0);
	waitpid(pid, &status, 0);
	check("a receiver that waits gets EIDRM",
	    WIFEXITED(status) && WEXITSTATUS(status) == 0);
	check("a removed queue gives EINVAL",
	    snd(id, 1, "x", 0) == -1 && errno == EINVAL);

	key = (key_t)(0x4d580000 | (getpid() & 0xffff));
	id = msgget(key, IPC_CREAT | IPC_EXCL | 0600);
	id2 = msgget(key, 0);
	check("msgget with a key finds the queue", id >= 0 && id2 == id);
	check("IPC_EXCL fails for an existing key",
	    msgget(key, IPC_CREAT | IPC_EXCL | 0600) == -1 &&
	    errno == EEXIST);
	snprintf(text, sizeof(text), "ipcs -q | grep -qw %d", id);
	r = system(text);
	check("ipcs lists the queue", WIFEXITED(r) && WEXITSTATUS(r) == 0);
	msgctl(id, IPC_RMID, NULL);
	return failures != 0;
}
