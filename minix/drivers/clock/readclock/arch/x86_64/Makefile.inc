# Makefile for arch-dependent readclock code
# The PC real-time clock code of i386 is the same on x86_64.
.include <bsd.own.mk>

HERE=${.CURDIR}/arch/i386
.PATH:  ${HERE}

SRCS += arch_readclock.c
