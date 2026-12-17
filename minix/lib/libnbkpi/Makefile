# The NetBSD kernel programming interface for driver processes (nbkpi.h).

CPPFLAGS+= -D_MINIX_SYSTEM -I${.CURDIR}/include -I${NETBSDSRCDIR}/sys

LIB=	nbkpi
SRCS=	autoconf.c bus_dma.c file.c kern.c pci.c thread.c timer.c uvm.c

# cv_wait() does not return in a process with one thread, but its
# declaration must not say so to the drivers.
COPTS.kern.c+= -Wno-missing-noreturn

.include <bsd.lib.mk>
