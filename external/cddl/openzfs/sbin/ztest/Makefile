PROG=	ztest
BINDIR=	/usr/bin
MAN=	ztest.1
SRCS=	ztest.c
ZFSLIBS=	zpool

.include "../Makefile.inc"

CPPFLAGS+=	${ZPOOLFLAGS}

.PATH:	${ZFSTOP}/cmd ${ZFSTOP}/man/man1

.include <bsd.prog.mk>
