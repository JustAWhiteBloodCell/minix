PROG=	newfs
MAN=	newfs.8
SRCS=	newfs.c mkfs.c geom_bsd_enc.c getdiskbyname.c
# mkfs.ufs is the name on Linux.
LINKS=	/sbin/newfs /sbin/mkfs.ufs

.include "../Makefile.inc"

.PATH:	${FBSD}/geom

.include <bsd.prog.mk>
