#	$NetBSD: Makefile.inc,v 1.14 2009/12/13 09:31:47 mrg Exp $

SRCS+=		rtld_start.S mdreloc.c

# XXX Should not be in CPPFLAGS!
CPPFLAGS+=	-fpic

CPPFLAGS+=	-DELFSIZE=32

# Call the DT_INIT_ARRAY and DT_FINI_ARRAY functions of the shared objects,
# in addition to DT_INIT and DT_FINI.
CPPFLAGS+=	-DHAVE_INITFINI_ARRAY

LDFLAGS+=	-Wl,-e,.rtld_start
