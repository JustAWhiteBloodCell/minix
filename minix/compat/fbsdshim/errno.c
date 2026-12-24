/*
 * The errno values of MINIX-CS (the NetBSD values) and of FreeBSD. Values
 * 1 to 84 are the same in both. FreeBSD has no ENODATA, ENOSR, ENOSTR and
 * ETIME: the shim gives the nearest FreeBSD value. The MINIX values for
 * IPC and servers (200 and more) become EIO.
 */
#include "shim.h"

#include <errno.h>

/* FreeBSD values above 84 (sys/sys/errno.h of FreeBSD). */
#define FBSD_EOPNOTSUPP	45
#define FBSD_ENOBUFS	55
#define FBSD_ETIMEDOUT	60
#define FBSD_EIO	5
#define FBSD_ECANCELED	85
#define FBSD_EILSEQ	86
#define FBSD_ENOATTR	87
#define FBSD_EBADMSG	89
#define FBSD_EMULTIHOP	90
#define FBSD_ENOLINK	91
#define FBSD_EPROTO	92

#define SAME_UNTIL	EOVERFLOW	/* 84 */

static const unsigned char above[] = {
	[EILSEQ]	= FBSD_EILSEQ,
	[ENOTSUP]	= FBSD_EOPNOTSUPP,
	[ECANCELED]	= FBSD_ECANCELED,
	[EBADMSG]	= FBSD_EBADMSG,
	[ENODATA]	= FBSD_ENOATTR,
	[ENOSR]		= FBSD_ENOBUFS,
	[ENOSTR]	= FBSD_EPROTO,
	[ETIME]		= FBSD_ETIMEDOUT,
	[ENOATTR]	= FBSD_ENOATTR,
	[EMULTIHOP]	= FBSD_EMULTIHOP,
	[ENOLINK]	= FBSD_ENOLINK,
	[EPROTO]	= FBSD_EPROTO,
};

/* Return the FreeBSD errno value of the positive MINIX value 'e'. */
int
fbsd_errno(int e)
{
	if (e >= 1 && e <= SAME_UNTIL)
		return e;
	if (e > SAME_UNTIL && (size_t) e < sizeof(above) && above[e] != 0)
		return above[e];
	return FBSD_EIO;
}
