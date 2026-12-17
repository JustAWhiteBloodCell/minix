# Makefile for the HD Audio driver: the NetBSD drivers hdaudio and hdafg
# on the NetBSD kernel programming interface (libnbkpi).
PROG=	hdaudio

.PATH:	${NETBSDSRCDIR}/sys/dev/hdaudio ${NETBSDSRCDIR}/sys/dev/pci

SRCS=	main.c audio_mi.c
SRCS+=	hdaudio_pci.c hdaudio.c hdafg.c hdafg_dd.c

# The NetBSD sources compile as kernel sources: nbkpi.h defines _KERNEL
# after the user headers.
CPPFLAGS+= -I${NETBSDSRCDIR}/minix/lib/libnbkpi/include \
	-I${NETBSDSRCDIR}/sys -include nbkpi.h

FILES=${PROG}.conf
FILESNAME=${PROG}
FILESDIR= /etc/system.conf.d

# libprop needs some functions that libminc does not have (strtoll, and
# the functions to write a property list to a file, which the driver does
# not call). They come from libc. libminc comes first, so that the
# output and the memory functions are those of a system process.
DPADD+= ${LIBNBKPI} ${LIBPROP} ${LIBSYS} ${LIBMINC} ${LIBC}
LDADD+= -lnbkpi -lprop -lsys -lminc -lc

.include <minix.service.mk>
