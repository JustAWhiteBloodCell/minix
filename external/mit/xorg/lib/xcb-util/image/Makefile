XCBUTIL=	image
XCBUTIL_PKG=	image
XCBUTIL_DIR=	image
XCBUTIL_VERSION=	0.4.1

SRCS=	xcb_image.c
INCS=	xcb_image.h xcb_pixel.h xcb_bitops.h

XCBUTIL_EXTRA_DPLIBS+=\
	xcb-shm		${.CURDIR}/../../libxcb/shm \
	xcb-util	${.CURDIR}/../util

.include "../xcb-util.mk"
