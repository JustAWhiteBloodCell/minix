# Makefile for the DTrace driver (/dev/dtrace/dtrace).
PROG=	dtrace
SRCS=	dtrace.c dtrace_xoroshiro128_plus.c mxdrv.c

FILES=${PROG}.conf
FILESNAME=${PROG}
FILESDIR= /etc/system.conf.d

# The framework is the CDDL code of NetBSD. dtrace.c includes the MINIX
# part, dtrace_minix.c, at its end. prelude.h and the headers in kshim-pre/
# and kshim/ give the kernel interfaces that the framework uses. mxdrv.c is
# the MINIX driver and uses the MINIX headers. mxif.h is the interface
# between the two parts.
OSNETDIR=	${NETBSDSRCDIR}/external/cddl/osnet
.PATH:	${OSNETDIR}/dist/uts/common/dtrace

CPPFLAGS.dtrace.c=	${FWCPPFLAGS}
CPPFLAGS.dtrace_xoroshiro128_plus.c=	${FWCPPFLAGS}
FWCPPFLAGS=	-include ${.CURDIR}/prelude.h \
		-I${.CURDIR}/kshim-pre \
		-I${.CURDIR} \
		-I${OSNETDIR}/sys \
		-I${OSNETDIR}/dist/uts/common \
		-I${.CURDIR}/kshim \
		-I${OSNETDIR}/dev/dtrace \
		-I${OSNETDIR}/dev/dtrace/x86 \
		-I${OSNETDIR}/dist/common/util

# The CDDL code has warnings with the MINIX compiler flags.
NOGCCERROR=	yes
NOCLANGERROR=	yes

DPADD+=	${LIBCHARDRIVER} ${LIBSYS}
LDADD+=	-lchardriver -lsys

.include <minix.service.mk>
