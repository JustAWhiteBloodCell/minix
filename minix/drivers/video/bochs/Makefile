# Makefile for the KMS driver of the Bochs display of QEMU: bochs_drv.c
# (libbochskpi) on the DRM core, LinuxKPI and the FreeBSD driver shim.
PROG=	bochs
# The program is large (the DRM core): it goes to /usr, not to the small
# root file system.
BINDIR=	/usr/service

SRCS=	main.c

FILES=${PROG}.conf
FILESNAME=${PROG}
FILESDIR= /etc/system.conf.d

# The driver registers with a SYSINIT in a linker set, which no symbol
# refers to: the process links all of libbochskpi.
DPADD+=	${LIBBOCHSKPI} ${LIBDRMKPI} ${LIBLINUXKPI} ${LIBFBSDKPI} \
	${LIBCHARDRIVER} ${LIBSYS} ${LIBPTHREAD} ${LIBC}
LDADD+=	-Wl,--whole-archive -lbochskpi -Wl,--no-whole-archive -ldrmkpi \
	-llinuxkpi -lfbsdkpi -lchardriver -lsys -lpthread -lc

.include <minix.service.mk>
