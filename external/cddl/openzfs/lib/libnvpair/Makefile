# libnvpair: lists of names and values. It uses XDR, which the C library of
# MINIX-CS does not have: its files are in this library.

LIB=	nvpair

.include "../Makefile.inc"

.PATH:	${ZFSTOP}/lib/libnvpair ${ZFSTOP}/module/nvpair \
	${NETBSDSRCDIR}/lib/libc/rpc
XDR_SRCS=	xdr.c xdr_array.c xdr_float.c xdr_mem.c
SRCS=	libnvpair.c libnvpair_json.c nvpair_alloc_system.c \
	nvpair_alloc_fixed.c nvpair.c fnvpair.c ${XDR_SRCS}

CPPFLAGS+=	-DHAVE_RPC_TYPES -DHAVE_CONFIG_H
# After all other headers: rpc/types.h, and rpc/xdr.h for the header with this
# name of libspl.
CPPFLAGS+=	-idirafter netbsdinc

.for f in ${XDR_SRCS}
CPPFLAGS.${f}+=	-I${NETBSDSRCDIR}/lib/libc/include -include sys/debug.h
.endfor

.include <bsd.lib.mk>
