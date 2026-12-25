# The UFS file server (docs/ufs.md): UFS of FreeBSD on libfbsdvfs.
.include <bsd.own.mk>
.include "${NETBSDSRCDIR}/minix/lib/libfbsdvfs/fbsdvfs.mk"

PROG=	ufs

.PATH:	${FBSD}/ufs/ffs ${FBSD}/ufs/ufs

# The FreeBSD files. The options FFS, QUOTA and so on are in the opt_*.h
# headers of libfbsdvfs.
UFS_SRCS=	ffs_alloc.c ffs_balloc.c ffs_inode.c ffs_snapshot.c \
		ffs_softdep.c ffs_subr.c ffs_tables.c ffs_vfsops.c \
		ffs_vnops.c ufs_acl.c ufs_bmap.c ufs_dirhash.c \
		ufs_extattr.c ufs_gjournal.c ufs_inode.c ufs_lookup.c \
		ufs_quota.c ufs_vfsops.c ufs_vnops.c
SRCS=		main.c ffs_notyet.c ${UFS_SRCS}

CPPFLAGS.ffs_notyet.c+= ${FBSDVFS_CPPFLAGS} -DFFS
.for f in ${UFS_SRCS}
CPPFLAGS.${f}+=	${FBSDVFS_CPPFLAGS} -DFFS
COPTS.${f}+=	-Wno-error
.endfor

# When the disk is gone (ENXIO), ffs_fsfail_cleanup_locked() starts a forced
# unmount. In MINIX-CS VFS owns the mounts: fbsdvfs_fsfail_unmount() keeps
# the file system mounted, and VFS unmounts it.
CPPFLAGS.ffs_vfsops.c+=	-Ddounmount=fbsdvfs_fsfail_unmount
# The service has no soft updates: ufs_softdep_mount() (ffs_notyet.c) clears
# their flag in the superblock.
CPPFLAGS.ffs_vfsops.c+=	-Dsoftdep_mount=ufs_softdep_mount

# make does not see a change of the CPPFLAGS above: the objects also
# depend on this Makefile.

# The SYSINITs of the libraries are in linker sets, which no symbol refers
# to: the program links all of libfbsdvfs.
DPADD+=	${LIBFBSDVFS} ${LIBFBSDKPI} ${LIBCHARDRIVER} ${LIBFSDRIVER} \
	${LIBBDEV} ${LIBSYS} ${LIBPTHREAD} ${LIBC}
LDADD+=	-Wl,--whole-archive -lfbsdvfs -Wl,--no-whole-archive -lfbsdkpi \
	-lchardriver -lfsdriver -lbdev -lsys -lpthread -lc

.include <minix.service.mk>

${OBJS}: ${.CURDIR}/Makefile
