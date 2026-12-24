PROG=	restore
MAN=	restore.8
SRCS=	main.c interactive.c restore.c dirs.c symtab.c tape.c utilities.c \
	compat.c

# The files of restore come before the files of dump: both programs have a
# main.c and a tape.c. compat.c is in this directory.
.PATH:	${.CURDIR}/../../dist/sbin/restore ${.CURDIR}

.include <bsd.prog.mk>
