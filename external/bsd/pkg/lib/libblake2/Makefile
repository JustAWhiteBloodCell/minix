# The BLAKE2 digest.

.include <bsd.init.mk>

LIB=		pkg_blake2

.PATH:		${PKGDIST}/external/blake2

SRCS=		blake2b-ref.c \
		blake2s-ref.c

CPPFLAGS+=	-I${PKGDIST}/compat

.include <bsd.lib.mk>
