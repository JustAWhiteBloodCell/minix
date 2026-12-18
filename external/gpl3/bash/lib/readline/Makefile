LIB=	readline

.include "../Makefile.inc"

.PATH:	${DIST}/lib/readline
CPPFLAGS+=	-I${DIST}/lib/readline

SRCS=	readline.c vi_mode.c funmap.c keymaps.c parens.c search.c \
	rltty.c complete.c bind.c isearch.c display.c signals.c \
	util.c kill.c undo.c macro.c input.c callback.c terminal.c \
	text.c nls.c misc.c history.c histexpand.c histfile.c histsearch.c \
	shell.c savestring.c mbutil.c tilde.c colors.c parse-colors.c \
	xmalloc.c xfree.c compat.c

.include <bsd.lib.mk>
