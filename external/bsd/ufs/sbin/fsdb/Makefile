PROG=	fsdb
MAN=	fsdb.8
SRCS=	fsdb.c fsdbutil.c prtblknos.c \
	dir.c ea.c fsutil.c inode.c pass1.c pass1b.c pass2.c pass3.c pass4.c \
	pass5.c setup.c utilities.c globs.c
# fsdb uses the files of fsck_ffs.

.include "../Makefile.inc"

.PATH:	${DIST}/sbin/fsck_ffs ${DIST}/tools/diag/prtblknos
CPPFLAGS+= -I${DIST}/sbin/fsck_ffs
DPADD+=	${LIBEDIT} ${LIBTERMINFO}
LDADD+=	-ledit -lterminfo

.include <bsd.prog.mk>
