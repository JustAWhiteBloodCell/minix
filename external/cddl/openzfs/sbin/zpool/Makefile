PROG=	zpool
MAN=	zpool.8
SRCS=	zpool_iter.c zpool_main.c zpool_util.c zpool_vdev.c zpool_vdev_minix.c
ZFSLIBS=	zfs share uutil zfsbootenv

.include "../Makefile.inc"

.PATH:	${ZFSTOP}/cmd/zpool ${ZFSTOP}/man/man8
CPPFLAGS+=	-I${ZFSTOP}/cmd/zpool

.include <bsd.prog.mk>
