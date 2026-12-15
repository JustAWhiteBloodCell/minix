# Makefile for arch-dependent framebuffer code
# The PC framebuffer code of i386 is the same on x86_64.
.include <bsd.own.mk>

HERE=${.CURDIR}/arch/i386
.PATH:  ${HERE}

SRCS +=	fb_arch.c
