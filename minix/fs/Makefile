.include <bsd.own.mk>

SUBDIR+=	mfs
SUBDIR+=	pfs

.if ${MKIMAGEONLY} == "no"
SUBDIR+=	ext2
SUBDIR+=	isofs
SUBDIR+=	procfs
SUBDIR+=	devfs ptyfs
SUBDIR+=	shmfs

.  if ${MACHINE_ARCH} == "i386" || ${MACHINE_ARCH} == "x86_64"
SUBDIR+=	vbfs
SUBDIR+=	virtiofs
.  endif # ${MACHINE_ARCH} == "i386" || ${MACHINE_ARCH} == "x86_64"
# The shim of the FreeBSD kernel is for amd64 only.
.  if ${MACHINE_ARCH} == "x86_64"
SUBDIR+=	ufs
.    if ${MKZFS} != "no"
SUBDIR+=	zfs
.    endif # ${MKZFS} != "no"
.  endif # ${MACHINE_ARCH} == "x86_64"
# libhgfs uses the VMware backdoor with 32-bit assembly.
.  if ${MACHINE_ARCH} == "i386"
SUBDIR+=	hgfs
.  endif # ${MACHINE_ARCH} == "i386"
.endif # ${MKIMAGEONLY} == "no"

.include <bsd.subdir.mk>
