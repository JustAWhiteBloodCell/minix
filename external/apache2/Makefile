#	$NetBSD: Makefile,v 1.4 2021/10/12 17:24:36 nia Exp $

.include <bsd.own.mk>

# MINIX builds the native LLVM and Clang when MKLLVMCMDS is set.
.if (${MKLLVM} != "no" && ${MKLLVMCMDS} != "no") || ${MKLLVMRT} != "no"
SUBDIR+= llvm
.endif

.include <bsd.subdir.mk>
