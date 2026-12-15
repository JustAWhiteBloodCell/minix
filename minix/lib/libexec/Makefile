# Makefile for libexec

LIB=	exec
INCS=	libexec.h
SRCS=	exec_elf.c exec_general.c

INCSDIR= /usr/include

# The x86_64 kernel links this library. The kernel runs in the top 2 GB of
# the address space, where only position-independent code of the small code
# model can run.
.if ${MACHINE_ARCH} == "x86_64"
CFLAGS+=	-fPIC
.endif

.include <bsd.lib.mk>
