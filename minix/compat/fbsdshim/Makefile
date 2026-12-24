# The FreeBSD shim (docs/freebsd-compat.md). VFS maps it into each FreeBSD
# process at FBSD_SHIM_BASE (<minix/com.h>), and the kernel sends each
# FreeBSD system call of the process to its entry.

MKMAN=		no
MKDEBUG=	no
USE_SSP=	no

.include <bsd.own.mk>

PROG=		fbsdshim
SRCS=		entry.S ipc.c shim.c errno.c lib.c sys_exec.c sys_file.c sys_kproc.c sys_kq.c sys_proc.c sys_route.c sys_signal.c sys_sock.c sys_sysctl.c sys_sysv.c sys_thr.c sys_tty.c sys_vm.c sys_wait.c
BINDIR=		/usr/libexec
BINMODE=	444

# No C library: the shim has no TLS of its own (%fs is the TLS of the
# FreeBSD program) and must not change the SSE registers of the program.
CPPFLAGS+=	-I${.CURDIR}
CFLAGS+=	-ffreestanding -fno-stack-protector -fno-builtin -fPIE \
		-mno-sse -mno-sse2 -mno-mmx -mno-avx -mno-red-zone
LDFLAGS+=	-nostdlib -static -Wl,-e,shim_entry \
		-Wl,-Ttext-segment=0x7EFFFE000000 -Wl,-z,max-page-size=0x1000 \
		-Wl,-z,noexecstack
LDADD=
DPADD=
NOLIBCSANITIZER=
NOSANITIZER=
MKPIE=		no
MKSTRIPIDENT=	no

.include <bsd.prog.mk>
