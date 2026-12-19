# Makefile for the Intel graphics driver: the i915 driver of drm-kmod on
# the DRM core, LinuxKPI and the FreeBSD driver shim (docs/device-model.md).
PROG=	i915
# The program is large (the DRM core and i915): it goes to /usr, not to the
# small root file system. /usr/etc/rc starts it after /usr is mounted.
BINDIR=	/usr/service

SRCS=	main.c

FILES=${PROG}.conf
FILESNAME=${PROG}
FILESDIR= /etc/system.conf.d

# The drivers and the DRM core register with SYSINITs in linker sets,
# which no symbol refers to: the process links all of libi915kpi. The shim
# uses the threads of libpthread and the full libc.
DPADD+=	${LIBI915KPI} ${LIBDRMKPI} ${LIBLINUXKPI} ${LIBFBSDKPI} \
	${LIBCHARDRIVER} ${LIBSYS} ${LIBPTHREAD} ${LIBC}
LDADD+=	-Wl,--whole-archive -li915kpi -Wl,--no-whole-archive -ldrmkpi \
	-llinuxkpi -lfbsdkpi -lchardriver -lsys -lpthread -lc

.include <minix.service.mk>
