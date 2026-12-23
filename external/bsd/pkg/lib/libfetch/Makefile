# The version of libfetch that pkg changed.

.include <bsd.init.mk>

LIB=		pkg_fetch

.PATH:		${PKGDIST}/external/fetch

SRCS=		common.c \
		fetch.c \
		http.c

CPPFLAGS+=	-I${PKGDIST}/compat -I${PKGDIST}
CPPFLAGS+=	-DWITH_SSL -DINET6 -DOPENSSL_API_COMPAT=0x10100000L

.include <bsd.lib.mk>
