PROG=	writeisofs
MAN=

CPPFLAGS+= -I${NETBSDSRCDIR}/minix/include/arch/${MACHINE_ARCH}/include
.if ${MACHINE_ARCH} == "i386" || ${MACHINE_ARCH} == "x86_64"
CPPFLAGS+= -I${NETBSDSRCDIR}/minix/include/arch/x86/include
.endif

.include <bsd.prog.mk>
