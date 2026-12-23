# Settings for the libraries and the program of pkg.

.if !defined(PKGSRCDIR)
.include <bsd.own.mk>

PKGSRCDIR:=	${.PARSEDIR}
PKGDIST:=	${PKGSRCDIR}/dist

# The warnings of the files of the release do not stop the build.
WARNS=		0
NOCLANGERROR=	yes
NOGCCERROR=	yes
NOLINT=		yes

CPPFLAGS+=	-D_NETBSD_SOURCE -D_OPENBSD_SOURCE
CPPFLAGS+=	-I${PKGSRCDIR}/include
CFLAGS+=	-std=gnu11 -Wno-pointer-sign

# For the library and the program of pkg.
PKG_CPPFLAGS=	-DHAVE_CONFIG_H -DPREFIX=\"\" \
		-I${PKGDIST} -I${PKGDIST}/libpkg -I${PKGDIST}/libpkg/pkg \
		-I${PKGDIST}/libpkg/repo -I${PKGDIST}/compat \
		-I${PKGDIST}/external/blake2 -I${PKGDIST}/external/fetch \
		-I${PKGDIST}/external/include \
		-I${PKGDIST}/external/libder/libder \
		-I${PKGDIST}/external/libecc/include \
		-I${PKGDIST}/external/libucl/include \
		-I${PKGDIST}/external/lua/src -I${PKGDIST}/external/picosat \
		-I${PKGDIST}/external/sqlite -I${PKGDIST}/external/uthash \
		-I${PKGDIST}/external/yxml

.endif # !defined(PKGSRCDIR)
