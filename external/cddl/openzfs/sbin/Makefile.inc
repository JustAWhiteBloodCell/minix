# Settings for the programs. A program includes this file before it uses
# ZFSTOP; <bsd.prog.mk> then includes it again. ZFSLIBS has the libraries, in
# the order of the link.

.if !defined(OPENZFSDIR)
.include "../Makefile.inc"

.for l in ${ZFSLIBS} zfs_core zutil nvpair icp avl spl tpool
LDADD+=		-L${ZFSOBJDIR.${l}} -l${l}
DPADD+=		${ZFSOBJDIR.${l}}/lib${l}.a
.endfor
LDADD+=		-lcrypto -lcrypt -lintl -lz -lm -lpthread
DPADD+=		${LIBCRYPTO} ${LIBCRYPT} ${LIBINTL} ${LIBZ} ${LIBM} ${LIBPTHREAD}
.endif
