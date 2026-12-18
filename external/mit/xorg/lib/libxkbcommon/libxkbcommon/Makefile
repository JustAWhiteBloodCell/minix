LIB=		xkbcommon
PKGCONFIG=	xkbcommon

.include "../fetch.mk"

.PATH:	${XKBCOMMONDIST}/src ${XKBCOMMONDIST}/src/compose \
	${XKBCOMMONDIST}/src/xkbcomp

# The files compose-*.c and xkbcomp-*.c include a source file whose name is
# also the name of a file in src. parser.c of the release is the output of
# bison for parser.y.
SRCS=	compose-parser.c compose-state.c paths.c table.c \
	action.c ast-build.c compat.c expr.c include.c keycodes.c \
	xkbcomp-keymap.c keymap-dump.c keywords.c xkbcomp-parser.c rules.c \
	scanner.c symbols.c types.c vmod.c xkbcomp.c \
	atom.c context.c context-priv.c keysym.c keysym-utf.c keymap.c \
	keymap-priv.c state.c text.c utf8.c utils.c

INCS=	xkbcommon.h xkbcommon-compat.h xkbcommon-compose.h \
	xkbcommon-keysyms.h xkbcommon-names.h

.include "../xkbcommon.mk"
