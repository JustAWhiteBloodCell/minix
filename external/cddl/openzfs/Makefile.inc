# Settings for the libraries and the programs of OpenZFS.

.if !defined(OPENZFSDIR)
.include <bsd.own.mk>

OPENZFSDIR=	${NETBSDSRCDIR}/external/cddl/openzfs
ZFSTOP=		${OPENZFSDIR}/dist

# The programs are on /usr, as the service /usr/service/zfs: the root file
# system is small, and the pools are imported after /usr is mounted.
BINDIR?=	/usr/sbin
# The files of OpenZFS are not changed for MINIX-CS: their warnings do not
# stop the build.
WARNS=		0
NOLINT=		yes

# These links in the object directory give a header of one of the trees when
# more than one tree has a header with this name (include/).
ZFSLINKS=	sysinc zfsdist netbsdinc
CLEANFILES+=	${ZFSLINKS}
DPSRCS+=	${ZFSLINKS}

sysinc:
	rm -f ${.TARGET}
	ln -s ${DESTDIR}/usr/include ${.TARGET}
zfsdist:
	rm -f ${.TARGET}
	ln -s ${ZFSTOP} ${.TARGET}
netbsdinc:
	rm -f ${.TARGET}
	ln -s ${NETBSDSRCDIR}/include ${.TARGET}

CPPFLAGS+=	-I. -I${OPENZFSDIR}/include
CPPFLAGS+=	-include ${OPENZFSDIR}/include/zfs_minix.h
CPPFLAGS+=	-DIN_BASE -DHAVE_ISSETUGID
CPPFLAGS+=	-I${ZFSTOP}/include
CPPFLAGS+=	-I${ZFSTOP}/lib/libspl/include
CPPFLAGS+=	-I${OPENZFSDIR}/include/os
CPPFLAGS+=	-I${ZFSTOP}/lib/libspl/include/os/freebsd
CPPFLAGS+=	-I${ZFSTOP}/module/icp/include
CPPFLAGS+=	-I${ZFSTOP}/lib/libzpool/include
CPPFLAGS+=	-I${ZFSTOP}/freebsd
CPPFLAGS+=	-idirafter ${ZFSTOP}/include/os/freebsd/zfs
CPPFLAGS+=	-D__x86_64
CPPFLAGS+=	-DSYSCONFDIR=\"/etc\" -DZFSEXECDIR=\"/usr/libexec/zfs\"
CPPFLAGS+=	-DPKGDATADIR=\"/usr/share/zfs\"
CPPFLAGS+=	-DTEXT_DOMAIN=\"zfs\"
# The structures of libzpool have more members with ZFS_DEBUG. Each file that
# uses the structures needs the flags of libzpool.
ZPOOLFLAGS=	-DZFS_DEBUG -DDEBUG=1
CFLAGS+=	-std=gnu99 -Wno-everything
# A pointer from a function without a declaration loses its upper 32 bits.
CFLAGS+=	-Werror=implicit-function-declaration -Werror=int-conversion

# The libraries in the order in which a program links them.
.for l in zdb zpool zfs share uutil zfsbootenv zfs_core zutil nvpair icp avl spl tpool
ZFSOBJDIR.${l}!=	if [ -d ${OPENZFSDIR}/lib/lib${l} ]; then \
	cd ${OPENZFSDIR}/lib/lib${l} && ${PRINTOBJDIR}; fi
.endfor

.endif # !defined(OPENZFSDIR)
