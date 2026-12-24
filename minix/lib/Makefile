.include <bsd.own.mk>

SUBDIR+=	libsys
SUBDIR+=	libmthread
SUBDIR+=	.WAIT

SUBDIR+=	libasyn
SUBDIR+=	libaudiodriver
SUBDIR+=	libbdev
SUBDIR+=	libblockdriver
SUBDIR+=	libbochskpi
SUBDIR+=	libchardriver
SUBDIR+=	libddekit
SUBDIR+=	libdevman
SUBDIR+=	libdrmkpi
SUBDIR+=	libexec
SUBDIR+=	libfbsdkpi
SUBDIR+=	libfsdriver
SUBDIR+=	libi915kpi
SUBDIR+=	libinputdriver
SUBDIR+=	liblinuxkpi
SUBDIR+=	liblwip
SUBDIR+=	libminc
SUBDIR+=	libminixfs
SUBDIR+=	libnbkpi
SUBDIR+=	libnetdriver
SUBDIR+=	libsffs
SUBDIR+=	libsockdriver
SUBDIR+=	libsockevent
SUBDIR+=	libtimers
SUBDIR+=	libusb
SUBDIR+=	libvtreefs

.if (${HAVE_LIBGCC} == "no")
SUBDIR+=	libgcc_s_empty
SUBDIR+=	librt_empty
.endif

.if (${MACHINE_ARCH} == "i386" || ${MACHINE_ARCH} == "x86_64")
SUBDIR+=	libacpi
SUBDIR+=	libvboxfs
SUBDIR+=	libvirtio
.endif

# The shim of the FreeBSD VFS is for amd64 only.
.if (${MACHINE_ARCH} == "x86_64")
SUBDIR+=	libfbsdvfs
.endif

# The VMware backdoor code of these libraries is 32-bit assembly.
.if (${MACHINE_ARCH} == "i386")
SUBDIR+=	libhgfs
SUBDIR+=	libvassert
.endif

.if (${MACHINE_ARCH} == "earm")
SUBDIR+=	libclkconf
SUBDIR+=	libgpio
SUBDIR+=	libi2cdriver
.endif

.if (${MKMAGIC} == "yes")
SUBDIR+=	libmagicrt
.endif

.include <bsd.buildinstall.mk>
.include <bsd.subdir.mk>
