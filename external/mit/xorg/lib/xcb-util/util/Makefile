XCBUTIL=	util
XCBUTIL_PKG=	util
XCBUTIL_DIR=	src
XCBUTIL_VERSION=	0.4.1

SRCS=	atoms.c event.c xcb_aux.c
INCS=	xcb_atom.h xcb_aux.h xcb_event.h xcb_util.h

SHLIB_MAJOR=	1

# xcb-atom, xcb-aux and xcb-event are the names of the libraries before
# xcb-util 0.3.8. Their pkg-config files give libxcb-util.
PKGCONFIG=	xcb-util xcb-atom xcb-aux xcb-event

# The pkg-config files are in the top directory of the package.
.for _pkg in ${PKGCONFIG}
PKGDIST.${_pkg}=	${NETBSDSRCDIR}/external/mit/xorg/lib/xcb-util/dist/util
.endfor

.include "../xcb-util.mk"
