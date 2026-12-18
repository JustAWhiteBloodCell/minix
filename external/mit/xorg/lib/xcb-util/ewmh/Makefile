XCBUTIL=	ewmh
XCBUTIL_PKG=	wm
XCBUTIL_DIR=	ewmh
XCBUTIL_VERSION=	0.4.2

# m4 makes ewmh.c and xcb_ewmh.h from the atom list.
SRCS=	ewmh.c
INCS=	xcb_ewmh.h
DPSRCS+=	xcb_ewmh.h
CLEANFILES+=	ewmh.c xcb_ewmh.h

SHLIB_MAJOR=	2

XCBUTIL_EXTRA_DPLIBS+=\
	xcb-util	${.CURDIR}/../util

.include "../xcb-util.mk"

CPPFLAGS+=	-I${.OBJDIR}

ewmh.c: ewmh.c.m4 atomlist.m4
	${_MKTARGET_CREATE}
	${TOOL_M4} -I${_XCBUTIL_SRCDIR} ${_XCBUTIL_SRCDIR}/ewmh.c.m4 > ${.TARGET}

xcb_ewmh.h: xcb_ewmh.h.m4 atomlist.m4
	${_MKTARGET_CREATE}
	${TOOL_M4} -I${_XCBUTIL_SRCDIR} ${_XCBUTIL_SRCDIR}/xcb_ewmh.h.m4 > ${.TARGET}

ewmh.o ewmh.pico ewmh.d: xcb_ewmh.h
