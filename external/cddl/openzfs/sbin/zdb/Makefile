PROG=	zdb
MAN=	zdb.8
SRCS=	zdb.c zdb_il.c
ZFSLIBS=	zdb zpool

.include "../Makefile.inc"

CPPFLAGS+=	${ZPOOLFLAGS}

.PATH:	${ZFSTOP}/cmd/zdb ${ZFSTOP}/man/man8

.include <bsd.prog.mk>
