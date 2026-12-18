#	MINIX: common rules of the xcb-util libraries.
#
#	Define before the include:
#	XCBUTIL		the name of the library: lib${LIB} is libxcb-${XCBUTIL}
#	XCBUTIL_PKG	the package directory in dist (util, image, ...)
#	XCBUTIL_DIR	the source directory in the package
#	XCBUTIL_VERSION	the version of the package
#	PKGCONFIG	the pkg-config modules (default: xcb-${XCBUTIL})
#	PKGDIST.<module> the directory of <module>.pc.in (default: the
#			source directory)

.include <bsd.own.mk>
.include "${.PARSEDIR}/fetch.mk"

LIB=	xcb-${XCBUTIL}

_XCBUTIL_SRCDIR=	${XCBUTILDIST}/${XCBUTIL_PKG}/${XCBUTIL_DIR}
.PATH:	${_XCBUTIL_SRCDIR}

CPPFLAGS+=	-I${_XCBUTIL_SRCDIR} -I${XCBUTILDIST}/util/src
CPPFLAGS+=	-DHAVE_VASPRINTF

INCSDIR=	${X11INCDIR}/xcb

LIBDPLIBS=\
	xcb	${XCBUTILSRC}/../libxcb/libxcb \
	${XCBUTIL_EXTRA_DPLIBS}

SHLIB_MAJOR?=	0
SHLIB_MINOR?=	0

PKGCONFIG?=	xcb-${XCBUTIL}
.for _pkg in ${PKGCONFIG}
PKGDIST.${_pkg}?=	${_XCBUTIL_SRCDIR}
PKGCONFIG_VERSION.${_pkg}=	${XCBUTIL_VERSION}
.endfor

NOLINT=	# defined

.include <bsd.x11.mk>
.include <bsd.lib.mk>
