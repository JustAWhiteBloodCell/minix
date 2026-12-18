PROG=		bash
BINDIR=		/bin

.include "../Makefile.inc"

.PATH:	${DIST} ${DIST}/doc

SRCS=	shell.c eval.c y.tab.c general.c make_cmd.c print_cmd.c \
	dispose_cmd.c execute_cmd.c variables.c copy_cmd.c error.c \
	expr.c flags.c jobs.c subst.c hashcmd.c hashlib.c mailcheck.c \
	trap.c input.c unwind_prot.c pathexp.c sig.c test.c version.c \
	alias.c array.c arrayfunc.c assoc.c braces.c bracecomp.c \
	bashhist.c bashline.c list.c stringlib.c locale.c findcmd.c \
	redir.c pcomplete.c pcomplib.c syntax.c xmalloc.c

MAN=	bash.1

BUILTINSOBJ!=	cd ${.CURDIR}/../builtins && ${PRINTOBJDIR}
SHOBJ!=		cd ${.CURDIR}/../lib/sh && ${PRINTOBJDIR}
RLOBJ!=		cd ${.CURDIR}/../lib/readline && ${PRINTOBJDIR}
GLOBOBJ!=	cd ${.CURDIR}/../lib/glob && ${PRINTOBJDIR}

# The shell includes "builtins/builtext.h" from the object tree.
CPPFLAGS+=	-I${BUILTINSOBJ:H} -I${.OBJDIR}

# The static libraries refer to each other. List libsh again after
# libreadline.
LDADD+=	-L${BUILTINSOBJ} -lbuiltins -L${GLOBOBJ} -lglob \
	-L${SHOBJ} -lsh -L${RLOBJ} -lreadline -lsh -lterminfo
DPADD+=	${BUILTINSOBJ}/libbuiltins.a ${GLOBOBJ}/libglob.a \
	${SHOBJ}/libsh.a ${RLOBJ}/libreadline.a ${LIBTERMINFO}

# syntax.c is the character class table of the parser. The host program
# mksyntax makes it.
mksyntax: ${DIST}/mksyntax.c
	${_MKTARGET_LINK}
	${HOST_CC} ${HOST_BASHFLAGS} -o ${.TARGET} ${.ALLSRC}

syntax.c: mksyntax
	${_MKTARGET_CREATE}
	./mksyntax -o ${.TARGET}

CLEANFILES+=	mksyntax syntax.c

.include <bsd.prog.mk>
