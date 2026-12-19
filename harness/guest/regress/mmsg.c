/*
 * sendmmsg(2) and recvmmsg(2) send and receive more than one datagram in
 * one call. OpenSSL 3 (QUIC) and curl use them.
 *
 * Root cause of the check: libc did not have the functions, thus programs
 * that use them did not link. libc makes them with sendmsg and recvmsg.
 * The check also shows MSG_WAITFORONE, the time limit and the error of
 * the first message.
 */
#include <sys/socket.h>
#include <sys/time.h>

#include <netinet/in.h>
#include <arpa/inet.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define NMSG	4

static int failures;

static void
fail(const char *what)
{
	printf("FAIL: %s (errno %d: %s)\n", what, errno, strerror(errno));
	failures++;
}

int
main(void)
{
	struct mmsghdr out[NMSG], in[NMSG + 2];
	struct iovec oiov[NMSG], iiov[NMSG + 2];
	char obuf[NMSG][16], ibuf[NMSG + 2][16];
	struct sockaddr_in sin;
	socklen_t sinlen = sizeof(sin);
	struct timespec ts;
	int sv[2], i, n;

	alarm(30);
	/* sv[0] sends to sv[1], both UDP sockets on the loopback interface. */
	sv[0] = socket(AF_INET, SOCK_DGRAM, 0);
	sv[1] = socket(AF_INET, SOCK_DGRAM, 0);
	memset(&sin, 0, sizeof(sin));
	sin.sin_family = AF_INET;
	sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (sv[0] < 0 || sv[1] < 0 ||
	    bind(sv[1], (struct sockaddr *)&sin, sizeof(sin)) != 0 ||
	    getsockname(sv[1], (struct sockaddr *)&sin, &sinlen) != 0 ||
	    connect(sv[0], (struct sockaddr *)&sin, sizeof(sin)) != 0) {
		fail("UDP sockets on the loopback interface");
		return 1;
	}

	memset(out, 0, sizeof(out));
	for (i = 0; i < NMSG; i++) {
		snprintf(obuf[i], sizeof(obuf[i]), "message %d", i);
		oiov[i].iov_base = obuf[i];
		oiov[i].iov_len = strlen(obuf[i]) + 1;
		out[i].msg_hdr.msg_iov = &oiov[i];
		out[i].msg_hdr.msg_iovlen = 1;
	}
	memset(in, 0, sizeof(in));
	for (i = 0; i < NMSG + 2; i++) {
		iiov[i].iov_base = ibuf[i];
		iiov[i].iov_len = sizeof(ibuf[i]);
		in[i].msg_hdr.msg_iov = &iiov[i];
		in[i].msg_hdr.msg_iovlen = 1;
	}

	n = sendmmsg(sv[0], out, NMSG, 0);
	if (n != NMSG)
		fail("sendmmsg does not send all messages");
	for (i = 0; i < n; i++)
		if (out[i].msg_len != oiov[i].iov_len)
			fail("sendmmsg gives a wrong msg_len");

	/* Let the network service queue all datagrams. */
	usleep(200000);

	/* MSG_WAITFORONE: return when no more messages are queued. */
	n = recvmmsg(sv[1], in, NMSG + 2, MSG_WAITFORONE, NULL);
	if (n != NMSG)
		fail("recvmmsg with MSG_WAITFORONE does not give the queued messages");
	for (i = 0; i < n && i < NMSG; i++)
		if (in[i].msg_len != oiov[i].iov_len ||
		    strcmp(ibuf[i], obuf[i]) != 0)
			fail("recvmmsg gives wrong data");

	/* No message and MSG_DONTWAIT: the error of the first message. */
	errno = 0;
	if (recvmmsg(sv[1], in, 2, MSG_DONTWAIT, NULL) != -1 ||
	    errno != EAGAIN)
		fail("recvmmsg without messages does not give EAGAIN");

	/* A time limit stops the call after the next message. */
	if (sendmmsg(sv[0], out, 1, 0) != 1)
		fail("sendmmsg of one message");
	ts.tv_sec = 0;
	ts.tv_nsec = 1;
	n = recvmmsg(sv[1], in, 1, 0, &ts);
	if (n != 1)
		fail("recvmmsg with a time limit does not give the message");

	close(sv[0]);
	close(sv[1]);
	return failures != 0;
}
