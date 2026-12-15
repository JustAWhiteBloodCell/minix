#include <sys/cdefs.h>
#include "namespace.h"

#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/ioc_mqueue.h>

#include <errno.h>
#include <fcntl.h>
#include <mqueue.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/*
 * POSIX message queues. The mqueue driver keeps the queues; see
 * <sys/ioc_mqueue.h>. A message queue descriptor is a file descriptor of
 * /dev/mqueue. mq_send(3), mq_receive(3), mq_timedsend(3) and
 * mq_timedreceive(3) are cancellation points: libpthread supplies them, and
 * they call the _sys_ functions.
 */

ssize_t	_sys_read(int, void *, size_t);
ssize_t	_sys_write(int, const void *, size_t);
int	_sys_mq_send(mqd_t, const char *, size_t, unsigned);
ssize_t	_sys_mq_receive(mqd_t, char *, size_t, unsigned *);
int	_sys___mq_timedsend50(mqd_t, const char *, size_t, unsigned,
	    const struct timespec *);
ssize_t	_sys___mq_timedreceive50(mqd_t, char *, size_t, unsigned *,
	    const struct timespec *);

#ifdef __weak_alias
__weak_alias(mq_send, _sys_mq_send)
__weak_alias(_mq_send, _sys_mq_send)
__weak_alias(mq_receive, _sys_mq_receive)
__weak_alias(_mq_receive, _sys_mq_receive)
__weak_alias(__mq_timedsend50, _sys___mq_timedsend50)
__weak_alias(__mq_timedreceive50, _sys___mq_timedreceive50)
#endif

/*
 * POSIX: the file mode creation mask applies to the mode of a new queue.
 * umask(2) is the only call that gives the mask, so set it back at once.
 */
static mode_t
process_umask(void)
{
	mode_t mask;

	mask = umask(0);
	(void)umask(mask);
	return mask;
}

/* Messages up to this size go through the stack. */
#define MQ_STACK_BUF	1024

static int
set_name(struct mq_open_req *req, const char *name)
{

	memset(req, 0, sizeof(*req));
	if (strlen(name) >= sizeof(req->name)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	strlcpy(req->name, name, sizeof(req->name));
	return 0;
}

mqd_t
mq_open(const char *name, int oflag, ...)
{
	struct mq_open_req req;
	struct mq_attr *attr;
	va_list ap;
	int fd, saved;

	if (set_name(&req, name) < 0)
		return (mqd_t)-1;
	req.oflag = oflag;
	if (oflag & O_CREAT) {
		va_start(ap, oflag);
		req.mode = (mode_t)va_arg(ap, int);
		attr = va_arg(ap, struct mq_attr *);
		va_end(ap);
		req.mode &= ~process_umask();
		if (attr != NULL) {
			req.has_attr = 1;
			req.attr = *attr;
		}
	}

	/* POSIX: exec closes the message queue descriptors. */
	fd = open(MQ_DEVICE, O_RDWR | O_CLOEXEC | (oflag & O_NONBLOCK));
	if (fd < 0) {
		if (errno == ENOENT || errno == ENXIO)
			errno = ENOSYS;
		return (mqd_t)-1;
	}
	if (ioctl(fd, MQIOC_OPEN, &req) < 0) {
		saved = errno;
		close(fd);
		errno = saved;
		return (mqd_t)-1;
	}
	return fd;
}

int
mq_close(mqd_t mqdes)
{

	return close(mqdes);
}

int
mq_unlink(const char *name)
{
	struct mq_open_req req;
	int fd, r, saved;

	if (set_name(&req, name) < 0)
		return -1;
	if ((fd = open(MQ_DEVICE, O_RDWR | O_CLOEXEC)) < 0) {
		if (errno == ENOENT || errno == ENXIO)
			errno = ENOSYS;
		return -1;
	}
	r = ioctl(fd, MQIOC_UNLINK, &req);
	saved = errno;
	close(fd);
	errno = saved;
	return r;
}

int
mq_getattr(mqd_t mqdes, struct mq_attr *attr)
{
	int flags;

	if ((flags = fcntl(mqdes, F_GETFL)) < 0)
		return -1;
	if (ioctl(mqdes, MQIOC_GETATTR, attr) < 0)
		return -1;
	attr->mq_flags = flags & O_NONBLOCK;
	return 0;
}

int
mq_setattr(mqd_t mqdes, const struct mq_attr * __restrict attr,
	struct mq_attr * __restrict oattr)
{
	int flags;

	if (oattr != NULL && mq_getattr(mqdes, oattr) < 0)
		return -1;
	if ((flags = fcntl(mqdes, F_GETFL)) < 0)
		return -1;
	/* POSIX: only mq_flags changes; the driver has the other fields. */
	flags = (flags & ~O_NONBLOCK) | (attr->mq_flags & O_NONBLOCK);
	return fcntl(mqdes, F_SETFL, flags) < 0 ? -1 : 0;
}

int
mq_notify(mqd_t mqdes, const struct sigevent *notification)
{
	struct mq_notify_req req;

	memset(&req, 0, sizeof(req));
	if (notification != NULL) {
		switch (notification->sigev_notify) {
		case SIGEV_NONE:
			req.signo = 0;
			break;
		case SIGEV_SIGNAL:
			req.signo = notification->sigev_signo;
			if (req.signo <= 0 || req.signo >= _NSIG) {
				errno = EINVAL;
				return -1;
			}
			break;
		default:
			errno = EINVAL;
			return -1;
		}
		req.set = 1;
	}
	return ioctl(mqdes, MQIOC_NOTIFY, &req);
}

static int
set_deadline(mqd_t mqdes, const struct timespec *abst)
{
	struct mq_deadline_req req;

	memset(&req, 0, sizeof(req));
	if (abst != NULL) {
		req.valid = 1;
		req.sec = abst->tv_sec;
		req.nsec = abst->tv_nsec;
	}
	return ioctl(mqdes, MQIOC_DEADLINE, &req);
}

static int
send_msg(mqd_t mqdes, const char *msg_ptr, size_t msg_len,
	unsigned msg_prio, const struct timespec *abst)
{
	char stackbuf[sizeof(struct mq_send_hdr) + MQ_STACK_BUF];
	struct mq_send_hdr hdr;
	size_t size;
	char *buf;
	ssize_t r;
	int saved;

	if (msg_len > MQ_MSGSIZE_MAX) {
		errno = EMSGSIZE;
		return -1;
	}
	if (abst != NULL && set_deadline(mqdes, abst) < 0)
		return -1;
	size = sizeof(hdr) + msg_len;
	if (msg_len <= MQ_STACK_BUF)
		buf = stackbuf;
	else if ((buf = malloc(size)) == NULL)
		return -1;
	hdr.prio = msg_prio;
	memcpy(buf, &hdr, sizeof(hdr));
	memcpy(buf + sizeof(hdr), msg_ptr, msg_len);
	r = _sys_write(mqdes, buf, size);
	saved = errno;
	if (buf != stackbuf)
		free(buf);
	errno = saved;
	return r < 0 ? -1 : 0;
}

static ssize_t
receive_msg(mqd_t mqdes, char *msg_ptr, size_t msg_len, unsigned *msg_prio,
	const struct timespec *abst)
{
	char stackbuf[sizeof(struct mq_recv_hdr) + MQ_STACK_BUF];
	struct mq_recv_hdr hdr;
	size_t size;
	char *buf;
	ssize_t r;
	int saved;

	/* The driver checks that the buffer has space for each message. */
	if (msg_len > MQ_MSGSIZE_MAX)
		msg_len = MQ_MSGSIZE_MAX;
	if (abst != NULL && set_deadline(mqdes, abst) < 0)
		return -1;
	size = sizeof(hdr) + msg_len;
	if (msg_len <= MQ_STACK_BUF)
		buf = stackbuf;
	else if ((buf = malloc(size)) == NULL)
		return -1;
	r = _sys_read(mqdes, buf, size);
	saved = errno;
	if (r >= (ssize_t)sizeof(hdr)) {
		memcpy(&hdr, buf, sizeof(hdr));
		memcpy(msg_ptr, buf + sizeof(hdr), hdr.len);
		if (msg_prio != NULL)
			*msg_prio = hdr.prio;
		r = hdr.len;
	} else if (r >= 0) {
		saved = EIO;
		r = -1;
	}
	if (buf != stackbuf)
		free(buf);
	errno = saved;
	return r;
}

int
_sys_mq_send(mqd_t mqdes, const char *msg_ptr, size_t msg_len,
	unsigned msg_prio)
{

	return send_msg(mqdes, msg_ptr, msg_len, msg_prio, NULL);
}

ssize_t
_sys_mq_receive(mqd_t mqdes, char *msg_ptr, size_t msg_len,
	unsigned *msg_prio)
{

	return receive_msg(mqdes, msg_ptr, msg_len, msg_prio, NULL);
}

int
_sys___mq_timedsend50(mqd_t mqdes, const char *msg_ptr, size_t msg_len,
	unsigned msg_prio, const struct timespec *abst)
{

	if (abst == NULL) {
		errno = EINVAL;
		return -1;
	}
	return send_msg(mqdes, msg_ptr, msg_len, msg_prio, abst);
}

ssize_t
_sys___mq_timedreceive50(mqd_t mqdes, char *msg_ptr, size_t msg_len,
	unsigned *msg_prio, const struct timespec *abst)
{

	if (abst == NULL) {
		errno = EINVAL;
		return -1;
	}
	return receive_msg(mqdes, msg_ptr, msg_len, msg_prio, abst);
}
