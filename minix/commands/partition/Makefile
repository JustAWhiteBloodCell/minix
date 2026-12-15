PROG=	partition
MAN=	partition.8

# We need this to find our partition.h while compiling natively
# on non-Minix.
CPPFLAGS+= -I${NETBSDSRCDIR}/minix/include/arch/${MACHINE_ARCH}/include
.if ${MACHINE_ARCH} == "i386" || ${MACHINE_ARCH} == "x86_64"
CPPFLAGS+= -I${NETBSDSRCDIR}/minix/include/arch/x86/include
.endif

.include <bsd.prog.mk>
