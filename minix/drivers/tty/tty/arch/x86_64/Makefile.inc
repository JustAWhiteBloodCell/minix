# Makefile for arch-dependent TTY code
# The PC console, keyboard and serial code of i386 is the same on x86_64.
.include <bsd.own.mk>

HERE=${.CURDIR}/arch/i386
.include "${HERE}/Makefile.fbcons"
.PATH:  ${HERE}

SRCS +=	console.c keyboard.c rs232.c
