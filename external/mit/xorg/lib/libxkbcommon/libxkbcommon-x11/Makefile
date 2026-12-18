LIB=		xkbcommon-x11
PKGCONFIG=	xkbcommon-x11

.include "../fetch.mk"

.PATH:	${XKBCOMMONDIST}/src ${XKBCOMMONDIST}/src/x11

# The files x11-*.c include a source file of src/x11 whose name is also
# the name of a file in src.
SRCS=	x11-keymap.c x11-state.c util.c \
	atom.c context-priv.c keymap-priv.c

INCS=	xkbcommon-x11.h

LIBDPLIBS=\
	xkbcommon	${.CURDIR}/../libxkbcommon \
	xcb-xkb		${.CURDIR}/../../libxcb/xkb \
	xcb		${.CURDIR}/../../libxcb/libxcb

.include "../xkbcommon.mk"
