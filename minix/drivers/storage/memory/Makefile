# Makefile for memory driver (MEMORY)
.include <bsd.own.mk>

USE_BITCODE:=no

PROG=	memory
SRCS=	memory.c imgrd.mfs
OBJS=	${SRCS:N*.h:R:S/$/.o/g}
MKBUILDEXT2RD?=	no

RAMDISK_PATH= ${NETBSDSRCDIR}/minix/drivers/storage/ramdisk
DPADD+=	${LIBBLOCKDRIVER} ${LIBCHARDRIVER}
LDADD+=	-lblockdriver -lchardriver

CPPFLAGS.memory.c+=	-I${NETBSDSRCDIR}/minix

imgrd.d: touch-genfiles
touch-genfiles:
	[ -e ../ramdisk/image ] || touch -t 197001020000.00 ../ramdisk/image


.SUFFIXES:      .mfs .c .o

# The BFD architecture and target of the object that holds the image.
.if ${MACHINE_ARCH} == "x86_64"
IMGRD_BFD_ARCH=		i386:x86-64
IMGRD_BFD_TARGET=	elf64-x86-64
.else
IMGRD_BFD_ARCH=		${MACHINE_CPU}
IMGRD_BFD_TARGET=	${MACHINE_GNU_PLATFORM}
.endif

.mfs.o:
	${_MKTARGET_CREATE}
	${OBJCOPY} -Ibinary -B${IMGRD_BFD_ARCH} -O${IMGRD_BFD_TARGET} $< $@

CLEANFILES+=	../ramdisk/image
# BJG - don't invoke parallel Makes
#../ramdisk/image: .PHONY
#	${MAKE} -C ${RAMDISK_PATH} image

CLEANFILES+=	imgrd.mfs
imgrd.mfs: ../ramdisk/image
	${HOST_LN} -fs ../ramdisk/image $@

.include <minix.service.mk>
