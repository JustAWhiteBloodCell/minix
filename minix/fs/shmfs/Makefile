# Makefile for the SHMFS server
.include <bsd.own.mk>

PROG=	shmfs
SRCS=	shmfs.c

DPADD+=	${LIBFSDRIVER} ${LIBSYS}
LDADD+=	-lfsdriver -lsys

.include <minix.service.mk>
