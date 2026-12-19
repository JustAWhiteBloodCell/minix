/*
 * sendmmsg(2) and recvmmsg(2): send or receive more than one message on a
 * socket with one call.
 *
 * The socket drivers of MINIX have no call for more than one message. Thus
 * these functions call sendmsg(2) or recvmsg(2) for each message. The
 * result is the same as for a kernel that sends or receives the messages
 * in one call, except that other threads can send or receive on the socket
 * between the messages.
 */

#include <sys/cdefs.h>
#include "namespace.h"

#include <sys/socket.h>
#include <sys/time.h>

#include <errno.h>
#include <limits.h>
#include <time.h>

int
sendmmsg(int s, struct mmsghdr *mmsg, unsigned int vlen, unsigned int flags)
{
	unsigned int i;
	ssize_t r;

	if (vlen > INT_MAX)
		vlen = INT_MAX;

	for (i = 0; i < vlen; i++) {
		r = sendmsg(s, &mmsg[i].msg_hdr, flags);
		if (r == -1) {
			/* Report the messages that were sent. */
			if (i > 0)
				break;
			return -1;
		}
		mmsg[i].msg_len = (unsigned int)r;
	}
	return (int)i;
}

int
recvmmsg(int s, struct mmsghdr *mmsg, unsigned int vlen, unsigned int flags,
	struct timespec *timeout)
{
	struct timespec now, deadline;
	unsigned int i;
	ssize_t r;

	if (vlen > INT_MAX)
		vlen = INT_MAX;

	/*
	 * As on NetBSD and Linux, the timeout is checked after each received
	 * message. It does not stop a receive call that waits.
	 */
	if (timeout != NULL) {
		if (timeout->tv_sec < 0 || timeout->tv_nsec < 0 ||
		    timeout->tv_nsec >= 1000000000L) {
			errno = EINVAL;
			return -1;
		}
		if (clock_gettime(CLOCK_MONOTONIC, &deadline) == -1)
			return -1;
		timespecadd(&deadline, timeout, &deadline);
	}

	for (i = 0; i < vlen; i++) {
		r = recvmsg(s, &mmsg[i].msg_hdr, flags & ~MSG_WAITFORONE);
		if (r == -1) {
			/* Report the messages that were received. */
			if (i > 0)
				break;
			return -1;
		}
		mmsg[i].msg_len = (unsigned int)r;

		/* After the first message, do not wait for more. */
		if (flags & MSG_WAITFORONE)
			flags |= MSG_DONTWAIT;

		if (timeout != NULL) {
			if (clock_gettime(CLOCK_MONOTONIC, &now) == -1)
				return (int)(i + 1);
			if (timespeccmp(&now, &deadline, >=))
				return (int)(i + 1);
		}
	}
	return (int)i;
}
