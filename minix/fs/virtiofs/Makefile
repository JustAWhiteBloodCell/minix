# Makefile for the virtio file system (VIRTIOFS) server
PROG=	virtiofs
SRCS=	virtiofs.c ops.c node.c vq.c
MAN=	virtiofs.8
WARNS?=	5

FILES=${PROG}.conf
FILESNAME=${PROG}
FILESDIR= /etc/system.conf.d

DPADD+=	${LIBSFFS} ${LIBVIRTIO} ${LIBFSDRIVER} ${LIBSYS}
LDADD+=	-lsffs -lvirtio -lfsdriver -lsys

.include <minix.service.mk>
