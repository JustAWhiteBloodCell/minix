LIB=		builtins
LIBISPRIVATE=	yes

.include "../Makefile.inc"

.PATH:	${DIST}/builtins

# The builtins are in .def files. The host program mkbuiltins makes a C
# source from each .def file, and builtins.c with builtext.h from all of
# them.
DEFS=	alias bind break builtin caller cd colon command declare echo \
	enable eval exec exit fc fg_bg hash help history jobs kill let \
	mapfile pushd read return set setattr shift source suspend test \
	times trap type ulimit umask wait getopts shopt printf complete
ALLDEFS=	${DEFS} reserved

SRCS=	builtins.c common.c evalfile.c evalstring.c getopt.c bashgetopt.c \
	${DEFS:=.c}

CPPFLAGS+=	-I${.OBJDIR} -I${BASHSRC}/include/builtins

mkbuiltins: ${DIST}/builtins/mkbuiltins.c
	${_MKTARGET_LINK}
	${HOST_CC} ${HOST_BASHFLAGS} -o ${.TARGET} ${.ALLSRC}

.for d in ${DEFS}
${d}.c: mkbuiltins ${DIST}/builtins/${d}.def
	${_MKTARGET_CREATE}
	./mkbuiltins -D ${DIST}/builtins ${DIST}/builtins/${d}.def
.endfor

builtins.c builtext.h: mkbuiltins ${ALLDEFS:S,^,${DIST}/builtins/,:=.def}
	${_MKTARGET_CREATE}
	./mkbuiltins -externfile builtext.h -structfile builtins.c \
	    -noproduction -D ${DIST}/builtins \
	    ${ALLDEFS:S,^,${DIST}/builtins/,:=.def}

${SRCS:N*.c}: builtext.h
${SRCS:.c=.o} ${SRCS:.c=.d}: builtext.h

DPSRCS+=	builtext.h
CLEANFILES+=	mkbuiltins builtins.c builtext.h ${DEFS:=.c}

.include <bsd.lib.mk>
