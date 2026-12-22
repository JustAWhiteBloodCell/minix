# Settings for the programs. A program includes this file before it uses
# ZFSTOP; <bsd.prog.mk> then includes it again.

.if !defined(OPENZFSDIR)
.include "../Makefile.inc"

# The programs are of no use without their assertions.
CPPFLAGS+=	-DDEBUG=1 -DZFS_DEBUG=1

.for l in zdb zpool zfs_core zutil nvpair icp avl spl tpool
LDADD+=		-L${ZFSOBJDIR.${l}} -l${l}
DPADD+=		${ZFSOBJDIR.${l}}/lib${l}.a
.endfor
LDADD+=		-lcrypto -lcrypt -lintl -lz -lm -lpthread
DPADD+=		${LIBCRYPTO} ${LIBCRYPT} ${LIBINTL} ${LIBZ} ${LIBM} ${LIBPTHREAD}
.endif
