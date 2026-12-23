# The functions of FreeBSD that libc may not have.

.include <bsd.init.mk>

LIB=		pkg_compat

.PATH:		${PKGDIST}/compat

SRCS=		humanize_number.c \
		strtonum.c

CPPFLAGS+=	-I${PKGDIST}/compat -I${PKGDIST}/libpkg

.include <bsd.lib.mk>
