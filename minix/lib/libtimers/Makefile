# Makefile for libtimers

LIB=	timers

SRCS=	\
	tmrs_set.c \
	tmrs_clr.c \
	tmrs_exp.c

# The x86_64 kernel links this library. The kernel runs in the top 2 GB of
# the address space, where only position-independent code of the small code
# model can run.
.if ${MACHINE_ARCH} == "x86_64"
CFLAGS+=	-fPIC
.endif

.include <bsd.lib.mk>
