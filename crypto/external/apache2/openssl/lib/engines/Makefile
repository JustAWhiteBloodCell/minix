#	$NetBSD: Makefile,v 1.1 2025/07/17 14:25:21 christos Exp $

.include "bsd.own.mk"

# OpenSSL engines.
SUBDIR= dasync loader_attic ossltest

.if !defined(__MINIX)
# MINIX: there is no /dev/crypto.
SUBDIR+= devcrypto
.endif

# VIA Padlock -- only makes sense for x86 which might be a VIA CPU
.if ${MACHINE_ARCH} == "i386" || ${MACHINE_ARCH} == "x86_64"
SUBDIR+=padlock
.endif

.include <bsd.subdir.mk>
