/*
 * The ioctl commands of the test driver cdev_drv.c, for the driver and for
 * the test program cdev_test.c.
 */
#ifndef _CDEV_TEST_H_
#define _CDEV_TEST_H_

#include <sys/ioccom.h>

struct fbt_stats {
	int	d_opens;	/* calls of d_open */
	int	d_closes;	/* calls of d_close */
	int	dtors;		/* destructors of the private data */
	int	interrupted;	/* reads that a cancel interrupted */
};

/* An address in the user process, which the driver writes with copyout. */
struct fbt_ptr {
	char	*buf;
	size_t	 len;
};

#define FBT_GETID	_IOR('f', 1, int)		/* the ID of the open */
#define FBT_STATS	_IOR('f', 2, struct fbt_stats)
#define FBT_ADD		_IOWR('f', 3, int)		/* add 1000 */
#define FBT_PTR		_IOW('f', 4, struct fbt_ptr)	/* copyout */
/* The name and the CPU of the thread of the driver that runs the ioctl. */
struct fbt_thread {
	char	name[32];
	int	cpu;
};
#define FBT_THREAD	_IOR('f', 5, struct fbt_thread)
/* Busy work in the driver: the count of loops. */
#define FBT_SPIN	_IOW('f', 6, int)

/* The driver reads the string at 'str' with copyinstr. */
struct fbt_str {
	const char *str;	/* in: the address in the user process */
	size_t	 max;		/* in: the size of the buffer of the driver */
	size_t	 done;		/* out: the length that copyinstr gives */
	int	 error;		/* out: the result of copyinstr */
	char	 text[64];	/* out: the start of the string */
};
#define FBT_STR		_IOWR('f', 7, struct fbt_str)

#define FBT_PTR_TEXT	"text from the driver"
#define FBT_FIFO	8192	/* the size of the data buffer */
#define FBT_MANY	300	/* the devices before "fbtest" (cdev_drv.c) */

#endif /* !_CDEV_TEST_H_ */
