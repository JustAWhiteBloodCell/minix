# $NetBSD: Makefile,v 1.1 2015/09/24 14:12:48 christos Exp $

NOMAN=yes
.include <bsd.own.mk>

TESTSDIR=	${TESTSBASE}/lib/libproc

.PATH: ${.CURDIR}/../dist/tests

TESTS_C+=	proc_test

BINDIR=         ${TESTSDIR}
PROGS=		target_prog

# MINIX links programs statically: the libraries come after their users.
# libproc and librtld_db use each other.
LDADD+=	-lproc -lrtld_db -lproc -lelf -lutil -lc++ -lm
DPADD+=	${LIBPROC} ${LIBRTLD_DB} ${LIBELF} ${LIBUTIL}

# Ensure that symbols aren't stripped from the test program, as they're needed
# for testing symbol lookup.
STRIP=

WARNS?=	6

.include <bsd.test.mk>
