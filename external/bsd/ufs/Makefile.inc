# Settings for the library and the programs of UFS.

.if !defined(UFSDIR)
.include <bsd.own.mk>

UFSDIR:=	${.PARSEDIR}
DIST:=		${UFSDIR}/dist
FBSD:=		${NETBSDSRCDIR}/sys/external/freebsd/sys

BINDIR?=	/sbin
# The files of FreeBSD are not changed for MINIX-CS: their warnings do not
# stop the build.
WARNS=		0
NOCLANGERROR=	yes
NOGCCERROR=	yes

# include/ has the headers of FreeBSD that MINIX-CS does not have. The link
# "ufs" in the object directory gives the UFS headers of FreeBSD, not those
# of NetBSD in /usr/include/ufs.
CPPFLAGS+=	-include ${UFSDIR}/include/fbsd_compat.h
CPPFLAGS+=	-I${UFSDIR}/include -I${DIST}/include -I. -I${DIST}/lib/libufs
CFLAGS+=	-std=gnu99

DPSRCS+=	ufs
CLEANFILES+=	ufs

ufs:
	rm -f ${.TARGET}
	ln -s ${FBSD}/ufs ${.TARGET}

LIBUFS_OBJDIR!=	cd ${UFSDIR}/lib/libufs && ${PRINTOBJDIR}

.endif # !defined(UFSDIR)
