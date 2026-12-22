# libufs: the access to the super block, the cylinder groups and the inodes
# of a UFS disk, and the functions of FreeBSD that the utilities use
# (compat.c).

LIBISPRIVATE=	yes
LIB=		ufs

.include "../../Makefile.inc"

.PATH:	${DIST}/lib/libufs ${DIST}/lib/libutil ${FBSD}/ufs/ffs \
	${FBSD}/libkern

SRCS=	block.c cgroup.c inode.c sblock.c type.c \
	ffs_subr.c ffs_tables.c gsb_crc32.c \
	expand_number.c compat.c

CPPFLAGS+=	-D_LIBUFS

.include <bsd.lib.mk>
