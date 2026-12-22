#	$NetBSD: Makefile,v 1.4 2017/09/17 00:00:39 sevan Exp $
.include <bsd.own.mk>

# We need more modular flag e.g. we can add dtrace to osnet later

.if ( ${MKZFS} != "no" || ${MKDTRACE} != "no" || ${MKCTF} != "no")
SUBDIR+= osnet
.endif

.if defined(__MINIX) && ${MACHINE_ARCH} == "x86_64"
SUBDIR+= openzfs
.endif

.include <bsd.subdir.mk>

