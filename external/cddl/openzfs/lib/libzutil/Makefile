# libzutil: names of disks, and the search for pools. The files for MINIX-CS
# are in this directory.

LIB=	zutil

.include "../Makefile.inc"

.PATH:	${ZFSTOP}/lib/libzutil ${ZFSTOP}/module/os/freebsd/zfs
SRCS=	zutil_device_path.c zutil_import.c zutil_nicenum.c zutil_pool.c \
	zutil_minix.c

CPPFLAGS+=	-I${ZFSTOP}/lib/libzutil

.include <bsd.lib.mk>
