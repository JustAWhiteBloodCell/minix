/*
 * The DTrace framework is kernel code. This driver runs it as a MINIX
 * process. This file is included before each source file: it includes the
 * C library headers without _KERNEL, and then defines _KERNEL for the
 * framework. The headers in kshim/ give the kernel interfaces that the
 * framework uses.
 */
#ifndef _DTRACE_PRELUDE_H_
#define _DTRACE_PRELUDE_H_

#include <sys/types.h>
#include <sys/param.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <sys/errno.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <unistd.h>
#include <stdarg.h>

/*
 * The driver links with the small C library of the system services. It has
 * no BSD memory functions: use the ISO C functions.
 */
#define bcopy(src, dst, len)	memmove((dst), (src), (len))
#define bzero(buf, len)		memset((buf), 0, (len))
#define bcmp(a, b, len)		memcmp((a), (b), (len))

#define _KERNEL 1

#endif /* _DTRACE_PRELUDE_H_ */
