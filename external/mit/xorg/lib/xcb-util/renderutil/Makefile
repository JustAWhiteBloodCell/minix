XCBUTIL=	render-util
XCBUTIL_PKG=	renderutil
XCBUTIL_DIR=	renderutil
XCBUTIL_VERSION=	0.3.10
PKGCONFIG=	xcb-renderutil

SRCS=	cache.c util.c glyph.c
INCS=	xcb_renderutil.h

XCBUTIL_EXTRA_DPLIBS+=\
	xcb-render	${.CURDIR}/../../libxcb/render

.include "../xcb-util.mk"
