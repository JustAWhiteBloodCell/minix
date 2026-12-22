# The VFS of FreeBSD for file servers (docs/ufs.md), on libfbsdkpi.
#
# The library has two parts, as libfbsdkpi:
# - The FreeBSD part: the files of FreeBSD and the files of the shim that use
#   the kernel headers of FreeBSD.
# - The host part (HOST_SRCS): it uses the headers of MINIX-CS, libsys,
#   libbdev and libfsdriver.
# Programs that use the library link with -lfbsdvfs -lfbsdkpi -lfsdriver
# -lbdev -lsys -lpthread.
.include <bsd.own.mk>
.include "fbsdvfs.mk"

LIB=	fbsdvfs

.PATH:	${FBSD}/kern ${FBSD}/libkern ${FBSD}/libkern/x86 ${FBSD}/fs/deadfs \
	${FBSD}/fs/mntfs

# The FreeBSD files.
FBSD_SRCS=	kern_lock.c kern_rangelock.c subr_hash.c vfs_default.c \
		vfs_hash.c vfs_init.c vfs_mount.c vfs_subr.c vfs_vnops.c \
		scanc.c crc32_sse42.c dead_vnops.c mntfs_vnops.c vnode_if.c
# The FreeBSD part of the shim.
SHIM_SRCS=	bio.c crc32c.c cred.c geom.c kern.c kproc.c namecache.c \
		notyet.c server.c
HOST_SRCS=	host.c mapcache.c service.c

SRCS=		${FBSD_SRCS} ${SHIM_SRCS} ${HOST_SRCS}
CLEANFILES+=	vnode_if.c

.for f in ${FBSD_SRCS} ${SHIM_SRCS}
CPPFLAGS.${f}+=	${FBSDVFS_CPPFLAGS} -I${FBSDKPIDIR} -I${.CURDIR}
.endfor
# Warnings in the FreeBSD files do not stop the build: these files are not
# changed for MINIX-CS. crc32c.c includes the FreeBSD file gsb_crc32.c.
.for f in ${FBSD_SRCS} crc32c.c
COPTS.${f}+=	-Wno-error
.endfor
# FreeBSD uses its atomic operations on signed variables also. The stand-ins
# for functions that no caller needs only call panic().
.for f in ${SHIM_SRCS}
COPTS.${f}+=	-Wno-pointer-sign -Wno-missing-noreturn
.endfor
.for f in ${HOST_SRCS}
CPPFLAGS.${f}+=	-D_MINIX_SYSTEM=1
.endfor

INCS=		include/fbsdvfs.h
INCSDIR=	/usr/include/fbsdkpi
INCSNAME_include_fbsdvfs.h= fbsdvfs.h

vnode_if.c: ${FBSD}/kern/vnode_if.src ${FBSD}/tools/vnode_if.awk
	${TOOL_AWK} -f ${FBSD}/tools/vnode_if.awk ${FBSD}/kern/vnode_if.src -c

.include <bsd.lib.mk>
