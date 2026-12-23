# $NetBSD: Makefile,v 1.1 2010/02/20 02:55:53 joerg Exp $

.include <bsd.init.mk>

.PATH:		${LIBARCHIVEDIR}/libarchive_fe

LIBISPRIVATE=	yes

LIB=		archive_fe
SRCS=		lafe_err.c lafe_explicit_bzero.c lafe_fnmatch.c lafe_getline.c \
		lafe_setmode.c line_reader.c passphrase.c
CPPFLAGS+=	-I${LIBARCHIVEDIR}/libarchive
NOMAN=		yes

.include <bsd.lib.mk>
