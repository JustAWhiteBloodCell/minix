PROG=	ffsinfo
MAN=	ffsinfo.8
SRCS=	ffsinfo.c debug.c
# debug.c is a file of growfs.
CPPFLAGS+= -DFS_DEBUG

.include "../Makefile.inc"

.PATH:	${DIST}/sbin/growfs
CPPFLAGS+= -I${DIST}/sbin/growfs

.include <bsd.prog.mk>
