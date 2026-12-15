# Makefile for the POSIX message queue driver (/dev/mqueue)
PROG=	mqueue
SRCS=	mqueue.c

FILES=${PROG}.conf
FILESNAME=${PROG}
FILESDIR= /etc/system.conf.d

DPADD+=	${LIBCHARDRIVER} ${LIBSYS} ${LIBTIMERS}
LDADD+=	-lchardriver -lsys -ltimers

.include <minix.service.mk>
