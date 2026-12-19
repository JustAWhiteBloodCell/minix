# The FreeBSD kernel programming interface for driver processes
# (docs/device-model.md).
#
# The library has two parts:
# - The FreeBSD part: the FreeBSD files and the files of the shim that use
#   the FreeBSD kernel headers. They are compiled as a FreeBSD kernel module
#   with the FreeBSD headers only (FBSDKPI_CPPFLAGS).
# - The host part (host.c): it uses the headers of MINIX-CS, libc and
#   POSIX threads.
# Programs that use the library link with -lfbsdkpi -lpthread.

FBSD=	${NETBSDSRCDIR}/sys/external/freebsd/sys

LIB=	fbsdkpi

.PATH:	${FBSD}/kern ${FBSD}/dev/pci ${FBSD}/x86/x86

# The FreeBSD files.
FBSD_SRCS=	busdma_machdep.c subr_bus.c subr_bus_dma.c \
		subr_eventhandler.c subr_hints.c subr_kobj.c subr_rman.c \
		subr_sbuf.c subr_taskqueue.c
# The kobj interfaces that makeobjops.awk makes from the .m files.
FBSD_IFS=	bus_if device_if pci_if
# The FreeBSD part of the shim.
SHIM_SRCS=	busdma.c callout.c kern.c lock.c pci.c stubs.c thread.c
# The host part. host_pci.c uses libsys: only system services use it.
HOST_SRCS=	host.c host_pci.c

SRCS=		${FBSD_SRCS} ${FBSD_IFS:=.c} ${SHIM_SRCS} ${HOST_SRCS}
CPPFLAGS.host_pci.c+=	-D_MINIX_SYSTEM=1
DPSRCS+=	${FBSD_IFS:=.h} machine x86
CLEANFILES+=	${FBSD_IFS:=.c} ${FBSD_IFS:=.h} machine x86

# The flags for FreeBSD code. The include directory of the shim comes
# first: its files replace FreeBSD files (machine/pcpu_aux.h). The object
# directory has the kobj interfaces and the links machine and x86.
FBSDKPI_CPPFLAGS= -nostdinc -ffreestanding -D__FreeBSD__=15 -D_KERNEL \
		-DKLD_MODULE -include ${.CURDIR}/include/fbsdkpi_rename.h \
		-I${.CURDIR}/include -I${.OBJDIR} -I${FBSD} \
		-I${FBSD}/contrib/ck/include

.for f in ${FBSD_SRCS} ${FBSD_IFS:=.c} ${SHIM_SRCS}
CPPFLAGS.${f}+=	${FBSDKPI_CPPFLAGS} -DINVARIANT_SUPPORT -I${.CURDIR}
.endfor
# Warnings in the FreeBSD files do not stop the build: these files are not
# changed for MINIX-CS.
.for f in ${FBSD_SRCS} ${FBSD_IFS:=.c}
COPTS.${f}+=	-Wno-error
.endfor

# The headers for FreeBSD code, in /usr/include/fbsdkpi with the paths that
# FreeBSD code uses: machine/ is amd64/include, x86/ is x86/include, and
# the ck headers are at the top. The shim replaces machine/pcpu_aux.h.
FBSDKPI_INCSDIR= /usr/include/fbsdkpi
FBSD_HDRS!=	sed -n 's,^sys/\(.*\.h\)$$,\1,p' ${FBSD}/../FILES
.for h in ${FBSD_HDRS:Namd64/include/pcpu_aux.h}
INCS+=		${FBSD}/${h}
INCSDIR_${FBSD:C,/,_,g}_${h:C,/,_,g}= ${:U${FBSDKPI_INCSDIR}/${h:H:S,^amd64/include,machine,:S,^x86/include,x86,:C,^contrib/ck/include/?,,}:C,/$,,}
INCSNAME_${FBSD:C,/,_,g}_${h:C,/,_,g}= ${h:T}
.endfor
SHIM_INCS=	fbsdkpi.h fbsdkpi_rename.h machine/pcpu_aux.h opt_bus.h \
		opt_acpi.h opt_ddb.h opt_iommu.h
.for h in ${SHIM_INCS}
INCS+=		include/${h}
INCSDIR_include_${h:C,/,_,g}= ${:U${FBSDKPI_INCSDIR}/${h:H:N.}:C,/$,,}
INCSNAME_include_${h:C,/,_,g}= ${h:T}
.endfor
INCS+=		${FBSD_IFS:=.h}
INCSDIR=	${FBSDKPI_INCSDIR}

machine:
	rm -f ${.TARGET}
	ln -s ${FBSD}/amd64/include ${.TARGET}

x86:
	rm -f ${.TARGET}
	ln -s ${FBSD}/x86/include ${.TARGET}

.for i in ${FBSD_IFS}
${i}.c ${i}.h: ${i}.m ${FBSD}/tools/makeobjops.awk
	${TOOL_AWK} -f ${FBSD}/tools/makeobjops.awk ${.ALLSRC:M*.m} -c -h
.endfor

.include <bsd.lib.mk>
