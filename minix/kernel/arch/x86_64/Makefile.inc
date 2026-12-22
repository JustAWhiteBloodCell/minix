# Makefile for the arch-dependent kernel code of x86_64.
#
# The files of this directory are the code that is different in long mode.
# The other files come from arch/i386: they are the same on the two
# architectures (the PC devices, the clock, the I/O helpers).
.include <bsd.own.mk>

HERE=${.CURDIR}/arch/${MACHINE_ARCH}
I386=${.CURDIR}/arch/i386
.PATH:	${HERE} ${I386}

# The kernel code model: the kernel runs in the top 2 GB of the address
# space. The kernel does not use the red zone, because interrupts use the
# kernel stack. The kernel does not use SSE: user processes own the FPU
# state.
CFLAGS+= -mcmodel=kernel -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mno-3dnow
CFLAGS+= -mno-avx -fno-pic -fno-pie
AFLAGS+= -mcmodel=kernel
LDFLAGS+= -z max-page-size=4096

# The hardware breakpoint code of i386 (breakpoints.c) has no caller.
USE_DEBUGREG:=	no

SRCS+=	head.S mpx.S klib.S pre_init.c protect.c memory.c pg_utils.c \
	exception.c arch_system.c arch_do_vmctl.c io.S \
	usermapped_glo_ipc.S

SRCS+=	arch_clock.c direct_tty_utils.c arch_reset.c do_iopenable.c \
	do_readbios.c do_sdevio.c i8259.c oxpcie.c usermapped_data_arch.c

.include "${NETBSDSRCDIR}/etc/fonts/Makefile.fbfont"
SRCS+=	direct_fb.c
direct_fb.o: fbfont.h

.ifdef CONFIG_SMP
SRCS += arch_smp.c trampoline.S
.endif

.if ${USE_ACPI} != "no"
SRCS+= acpi.c
CPPFLAGS+= -DUSE_ACPI
.endif

.if ${USE_APIC} != "no"
SRCS+= apic.c apic_asm.S
CPPFLAGS+= -DUSE_APIC
.endif

.if ${USE_WATCHDOG} != "no"
SRCS+= arch_watchdog.c
CPPFLAGS+= -DUSE_WATCHDOG
.endif

klib.o mpx.o head.o: procoffsets.h

SRCS+= procoffsets.h

PROCOFFSETSCF=procoffsets.cf

.PATH: ${NETBSDSRCDIR}/minix/include/arch/${MACHINE_ARCH}/include

procoffsets.h: ${PROCOFFSETSCF} kernel.h proc.h stackframe.h archtypes.h
	${_MKTARGET_CREATE}
	${TOOL_CAT} ${HERE}/${PROCOFFSETSCF} | \
		${TOOL_GENASSYM} -- ${CC} ${CFLAGS:N-Wa,*} \
		${CPPFLAGS} ${PROF} ${GENASSYM_CPPFLAGS} >$@.tmp && \
	  mv -f $@.tmp $@

sconst.h: procoffsets.h
head.o klib.o mpx.o: sconst.h

# The boot loaders load a multiboot kernel only as a 32-bit ELF image. The
# kernel stays an ELF64 image with symbols; kernel32 is the copy that the
# boot loader reads.
realall: kernel32
kernel32: kernel
	${_MKTARGET_CREATE}
	${OBJCOPY} -O elf32-i386 kernel ${.TARGET}
CLEANFILES+= kernel32
