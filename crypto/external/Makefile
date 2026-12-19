#	$NetBSD: Makefile,v 1.3 2013/02/12 20:55:37 christos Exp $

.include <bsd.own.mk>

.if (${MKCRYPTO} != "no")
#MINIX: Not yet imported: cpl
SUBDIR+= apache2 .WAIT bsd mpl
.endif

.include <bsd.subdir.mk>
