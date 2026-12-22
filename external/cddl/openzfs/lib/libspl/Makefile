# libspl: the interfaces of Solaris, and the functions that MINIX-CS does not
# have (compat.c).

LIB=	spl

.include "../Makefile.inc"

.PATH:	${ZFSTOP}/lib/libspl ${ZFSTOP}/lib/libspl/os/freebsd
SRCS=	assert.c atomic.c backtrace.c getexecname.c getmntany.c gethostid.c \
	list.c mkdirp.c mnttab.c page.c timestamp.c tunables.c \
	compat.c

.include <bsd.lib.mk>
