# The flags for the code of FreeBSD file systems (docs/ufs.md): the files of
# libfbsdvfs and of the file systems that use it. FBSDVFS_CPPFLAGS has the
# flags of the preprocessor. The object directory gets the links machine and
# x86 to the headers of the architecture.
.if !defined(FBSDVFSDIR)
FBSDVFSDIR:=	${.PARSEDIR}
FBSD=		${NETBSDSRCDIR}/sys/external/freebsd/sys
FBSDKPIDIR=	${NETBSDSRCDIR}/minix/lib/libfbsdkpi

# The installed headers of libfbsdkpi have the generated interfaces.
FBSDVFS_CPPFLAGS= -nostdinc -ffreestanding -D__FreeBSD__=15 -D_KERNEL \
		-DKLD_MODULE -DINVARIANT_SUPPORT \
		-include ${FBSDKPIDIR}/include/fbsdkpi_rename.h \
		-I${FBSDVFSDIR}/include -I${FBSDKPIDIR}/include -I${.OBJDIR} \
		-I${FBSD} -I${FBSD}/contrib/ck/include \
		-I${DESTDIR}/usr/include/fbsdkpi

DPSRCS+=	machine x86
CLEANFILES+=	machine x86
# Directories of .PATH have directories with these names.
.NOPATH: machine x86

machine:
	rm -f ${.TARGET}
	ln -s ${FBSD}/amd64/include ${.TARGET}

x86:
	rm -f ${.TARGET}
	ln -s ${FBSD}/x86/include ${.TARGET}
.endif
