# Makefile for the HD Audio driver: the NetBSD drivers hdaudio and hdafg,
# and the NetBSD audio layer, on the NetBSD kernel programming interface
# (libnbkpi).
PROG=	hdaudio

.PATH:	${NETBSDSRCDIR}/sys/dev/hdaudio ${NETBSDSRCDIR}/sys/dev/pci \
	${NETBSDSRCDIR}/sys/dev/audio

SRCS=	main.c
SRCS+=	audio.c alaw.c linear.c mulaw.c
SRCS+=	hdaudio_pci.c hdaudio.c hdafg.c hdafg_dd.c

# The NetBSD sources compile as kernel sources: nbkpi.h defines _KERNEL
# and _KERNEL_OPT after the user headers. The headers that config(1) makes
# for a NetBSD kernel (opt_*.h, audio.h) are in this directory.
CPPFLAGS+= -I${.CURDIR} \
	-I${NETBSDSRCDIR}/minix/lib/libnbkpi/include \
	-I${NETBSDSRCDIR}/sys -include nbkpi.h

FILES=${PROG}.conf
FILESNAME=${PROG}
FILESDIR= /etc/system.conf.d

# libprop needs some functions that libminc does not have (strtoll, and
# the functions to write a property list to a file, which the driver does
# not call). They come from libc. libminc comes first, so that the
# output and the memory functions are those of a system process.
DPADD+= ${LIBNBKPI} ${LIBCHARDRIVER} ${LIBMTHREAD} ${LIBPROP} ${LIBSYS} \
	${LIBTIMERS} ${LIBMINC} ${LIBC}
LDADD+= -lnbkpi -lchardriver -lmthread -lprop -lsys -ltimers -lminc -lc

.include <minix.service.mk>
