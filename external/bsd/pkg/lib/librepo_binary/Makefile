# The repositories of binary packages.

.include <bsd.init.mk>

LIB=		pkg_repo_binary

.PATH:		${PKGDIST}/libpkg/repo/binary

SRCS=		binary.c \
		common.c \
		fetch.c \
		init.c \
		query.c \
		update.c

CPPFLAGS+=	${PKG_CPPFLAGS}

.include <bsd.lib.mk>
