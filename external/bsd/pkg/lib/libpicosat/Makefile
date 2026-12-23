# The solver of the dependencies.

.include <bsd.init.mk>

LIB=		pkg_picosat

.PATH:		${PKGDIST}/external/picosat

SRCS=		picosat.c \
		version.c

CPPFLAGS+=	-DNGETRUSAGE

.include <bsd.lib.mk>
