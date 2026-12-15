/*	sys/ioc_mqueue.h - the interface of the POSIX message queue driver.
 *
 * libc and librt use /dev/mqueue for mq_open(3) and the other mq_*
 * functions. Each open of /dev/mqueue gives a new descriptor (a clone). The
 * descriptor is not bound to a queue until MQIOC_OPEN. Then:
 *
 * - write(2) sends a message: a struct mq_send_hdr, then the text.
 * - read(2) receives a message: the driver writes a struct mq_recv_hdr,
 *   then the text. The buffer must have space for the largest message.
 * - select(2) tells if there is a message (read) or space (write).
 * - O_NONBLOCK on the descriptor gives EAGAIN instead of a wait.
 */

#ifndef _SYS_IOC_MQUEUE_H
#define _SYS_IOC_MQUEUE_H

#include <minix/ioctl.h>
#include <sys/types.h>
#include <sys/mqueue.h>
#include <limits.h>

#define MQ_DEVICE	"/dev/mqueue"

/* The most messages and the largest message of a queue. */
#define MQ_MAXMSG_MAX	64
#define MQ_MSGSIZE_MAX	16384

/* The attributes of a new queue without attributes in mq_open(3). */
#define MQ_DEF_MAXMSG	10
#define MQ_DEF_MSGSIZE	8192

struct mq_open_req {
	char		name[NAME_MAX + 1];	/* with the slash */
	int		oflag;		/* O_RDONLY etc., O_CREAT, O_EXCL */
	mode_t		mode;		/* permissions of a new queue */
	int		has_attr;	/* use 'attr' for a new queue */
	struct mq_attr	attr;		/* mq_maxmsg and mq_msgsize */
};

struct mq_notify_req {
	int		set;		/* 1: register, 0: remove */
	int		signo;		/* signal to send; 0: none */
};

/* An absolute time-out (CLOCK_REALTIME) for the next read(2) or write(2)
 * of the calling thread on the descriptor. 'valid' 0 removes it.
 */
struct mq_deadline_req {
	int		valid;
	int64_t		sec;
	int32_t		nsec;
};

struct mq_send_hdr {
	unsigned int	prio;		/* priority of the message */
};

struct mq_recv_hdr {
	unsigned int	prio;		/* priority of the message */
	size_t		len;		/* size of the text */
};

#define MQIOC_OPEN	_IOW('Q', 1, struct mq_open_req)
#define MQIOC_UNLINK	_IOW('Q', 2, struct mq_open_req)	/* name only */
#define MQIOC_GETATTR	_IOR('Q', 3, struct mq_attr)
#define MQIOC_NOTIFY	_IOW('Q', 4, struct mq_notify_req)
#define MQIOC_DEADLINE	_IOW('Q', 5, struct mq_deadline_req)

#endif /* _SYS_IOC_MQUEUE_H */
