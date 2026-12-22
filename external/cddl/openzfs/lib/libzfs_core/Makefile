# libzfs_core: the calls of the ZFS service.

LIB=	zfs_core

.include "../Makefile.inc"

.PATH:	${ZFSTOP}/lib/libzfs_core
SRCS=	libzfs_core.c zfs_core_ioctl.c

CPPFLAGS+=	-I${ZFSTOP}/lib/libzfs_core
# The size of the reads and writes of "zfs send" and "zfs receive".
CPPFLAGS+=	"-DBIG_PIPE_SIZE=(64 * 1024)"

.include <bsd.lib.mk>
