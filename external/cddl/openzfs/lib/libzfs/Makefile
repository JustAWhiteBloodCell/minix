# libzfs: the operations of zpool(8) and zfs(8). zfs_minix.c has the functions
# for MINIX-CS.

LIB=	zfs

.include "../Makefile.inc"

.PATH:	${ZFSTOP}/lib/libzfs ${ZFSTOP}/module/zcommon
SRCS=	libzfs_changelist.c libzfs_config.c libzfs_crypto.c \
	libzfs_dataset.c libzfs_diff.c libzfs_import.c libzfs_iter.c \
	libzfs_mount.c libzfs_pool.c libzfs_sendrecv.c libzfs_status.c \
	libzfs_util.c zfs_minix.c
# Functions that the kernel module also has. LIB_ZPOOL_BUILD: the service has
# all the features and properties that these files know. Without it, libzfs
# reads a list of the module from the sysfs of Linux.
COMMON_SRCS=	cityhash.c zfeature_common.c zfs_comutil.c zfs_deleg.c \
	zfs_fletcher.c zfs_fletcher_avx512.c zfs_fletcher_intel.c \
	zfs_fletcher_sse.c zfs_fletcher_superscalar.c \
	zfs_fletcher_superscalar4.c zfs_namecheck.c zfs_prop.c zfs_valstr.c \
	zpool_prop.c zprop_common.c
SRCS+=	${COMMON_SRCS}
.for f in ${COMMON_SRCS}
CPPFLAGS.${f}+=	-DLIB_ZPOOL_BUILD
.endfor

CPPFLAGS+=	-I${ZFSTOP}/lib/libzfs -I${ZFSTOP}/lib/libshare

.include <bsd.lib.mk>
