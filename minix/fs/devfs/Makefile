# Makefile for the devfs server
.include <bsd.own.mk>

PROG=	devfs
SRCS=	devfs.c node.c disk.c list.c rules.c

CPPFLAGS+= -I${NETBSDSRCDIR}/minix/servers

DPADD+=	${LIBVTREEFS} ${LIBFSDRIVER} ${LIBBDEV} ${LIBSYS}
LDADD+=	-lvtreefs -lfsdriver -lbdev -lsys

.include <minix.service.mk>
