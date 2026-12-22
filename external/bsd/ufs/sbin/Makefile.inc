# Settings for the programs. A program includes this file before it uses
# DIST or FBSD; <bsd.prog.mk> then includes it again.

.if !defined(UFSDIR)
.include "../Makefile.inc"

.PATH:	${DIST}/sbin/${PROG}

DPADD+=	${LIBUFS_OBJDIR}/libufs.a ${LIBUTIL}
LDADD+=	-L${LIBUFS_OBJDIR} -lufs -lutil
.endif # !defined(UFSDIR)
