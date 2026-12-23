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

.PATH:	${FBSD}/kern ${FBSD}/dev/pci ${FBSD}/x86/x86 ${FBSD}/x86/pci \
	${FBSD}/dev/backlight \
	${FBSD}/dev/iicbus ${FBSD}/contrib/ck/src ${FBSD}/libkern \
	${FBSD}/compat/linuxkpi/common/src

# The FreeBSD files.
FBSD_SRCS=	busdma_machdep.c ck_epoch.c subr_bus.c subr_bus_dma.c \
		subr_eventhandler.c subr_gtaskqueue.c subr_hints.c subr_kobj.c \
		subr_pctrie.c subr_rman.c subr_sbuf.c subr_sglist.c \
		subr_taskqueue.c subr_ticks.S qsort_r.c iicbb.c iicbus.c \
		iiconf.c pci_early_quirks.c backlight.c subr_unit.c
# The kobj interfaces that makeobjops.awk makes from the .m files.
# lkpi_iic_if is the interface of the I2C adapters of LinuxKPI.
FBSD_IFS=	bus_if device_if pci_if pci_iov_if backlight_if pcib_if \
		iicbus_if iicbb_if lkpi_iic_if
# The FreeBSD part of the shim.
SHIM_SRCS=	busdma.c callout.c cdev.c clock.c counter.c hostb.c kern.c \
		lock.c machdep.c notyet.c novfs.c pci.c proc.c rwsx.c \
		sleepq.c stubs.c firmware.c pager.c smr.c thread.c uma.c \
		vmdata.c vgapci.c vmpage.c
# The host part. host_cdev.c, host_log.c, host_pci.c and host_tty.c use
# libsys: only
# system services use them.
HOST_SRCS=	host.c host_cdev.c host_log.c host_mem.c host_page.c host_pci.c \
		host_tty.c

SRCS=		${FBSD_SRCS} ${FBSD_IFS:=.c} ${SHIM_SRCS} ${HOST_SRCS}
CPPFLAGS.host_cdev.c+=	-D_MINIX_SYSTEM=1
CPPFLAGS.host_log.c+=	-D_MINIX_SYSTEM=1
CPPFLAGS.host_page.c+=	-D_MINIX_SYSTEM=1
CPPFLAGS.host_pci.c+=	-D_MINIX_SYSTEM=1
CPPFLAGS.host_tty.c+=	-D_MINIX_SYSTEM=1
# The vnode interface headers that vnode_if.awk makes from vnode_if.src.
VNODE_IF_HDRS=	vnode_if.h vnode_if_newproto.h vnode_if_typedef.h
DPSRCS+=	${FBSD_IFS:=.h} ${VNODE_IF_HDRS} machine x86
CLEANFILES+=	${FBSD_IFS:=.c} ${FBSD_IFS:=.h} ${VNODE_IF_HDRS} machine x86

# The flags for FreeBSD code. The include directory of the shim comes
# first: its files replace FreeBSD files (machine/atomic.h,
# machine/counter.h and machine/pcpu_aux.h). The object directory has the kobj interfaces and
# the links machine and x86.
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
# hostb.c and vgapci.c include the FreeBSD files dev/pci/hostb_pci.c and
# dev/pci/vga_pci.c.
COPTS.hostb.c+=		-Wno-error
COPTS.vgapci.c+=	-Wno-error

# The headers for FreeBSD code, in /usr/include/fbsdkpi with the paths that
# FreeBSD code uses: machine/ is amd64/include, x86/ is x86/include, and
# the ck headers are at the top. The shim replaces machine/counter.h and
# machine/pcpu_aux.h. Its machine/atomic.h and machine/vmparam.h include
# the FreeBSD headers as amd64/include/atomic.h and
# amd64/include/vmparam.h.
FBSDKPI_INCSDIR= /usr/include/fbsdkpi
FBSD_HDRS!=	sed -n 's,^sys/\(.*\.h\)$$,\1,p' ${FBSD}/../FILES
# The headers of LinuxKPI (compat/linuxkpi) are for liblinuxkpi.
.for h in ${FBSD_HDRS:Namd64/include/pcpu_aux.h:Namd64/include/counter.h:Namd64/include/atomic.h:Namd64/include/vmparam.h:Ncompat/*}
INCS+=		${FBSD}/${h}
INCSDIR_${FBSD:C,/,_,g}_${h:C,/,_,g}= ${:U${FBSDKPI_INCSDIR}/${h:H:S,^amd64/include,machine,:S,^x86/include,x86,:C,^contrib/ck/include/?,,}:C,/$,,}
INCSNAME_${FBSD:C,/,_,g}_${h:C,/,_,g}= ${h:T}
.endfor
INCS+=		${FBSD}/amd64/include/atomic.h
INCSDIR_${FBSD:C,/,_,g}_amd64_include_atomic.h= ${FBSDKPI_INCSDIR}/amd64/include
INCSNAME_${FBSD:C,/,_,g}_amd64_include_atomic.h= atomic.h
INCS+=		${FBSD}/amd64/include/vmparam.h
INCSDIR_${FBSD:C,/,_,g}_amd64_include_vmparam.h= ${FBSDKPI_INCSDIR}/amd64/include
INCSNAME_${FBSD:C,/,_,g}_amd64_include_vmparam.h= vmparam.h
SHIM_INCS=	fbsdkpi.h fbsdkpi_copy.h fbsdkpi_rename.h \
		machine/atomic.h machine/counter.h \
		machine/pcpu_aux.h machine/vmparam.h \
		opt_bus.h \
		opt_acpi.h opt_ddb.h opt_iommu.h opt_global.h opt_platform.h \
		opt_stack.h
.for h in ${SHIM_INCS}
INCS+=		include/${h}
INCSDIR_include_${h:C,/,_,g}= ${:U${FBSDKPI_INCSDIR}/${h:H:N.}:C,/$,,}
INCSNAME_include_${h:C,/,_,g}= ${h:T}
.endfor
INCS+=		${FBSD_IFS:=.h} ${VNODE_IF_HDRS}
INCSDIR=	${FBSDKPI_INCSDIR}

# The directories of .PATH have directories with these names.
.NOPATH: machine x86

machine:
	rm -f ${.TARGET}
	ln -s ${FBSD}/amd64/include ${.TARGET}

x86:
	rm -f ${.TARGET}
	ln -s ${FBSD}/x86/include ${.TARGET}

.for i in ${FBSD_IFS}
${i}.c ${i}.h: ${i}.m ${FBSD}/tools/makeobjops.awk
	${TOOL_AWK} -f ${FBSD}/tools/makeobjops.awk ${.ALLSRC:M*.m} -c -h
	# The headers go to the system: remove the path of the checkout.
	${TOOL_SED} -e 's;${NETBSDSRCDIR}/;;' ${i}.h >${i}.h.tmp
	mv -f ${i}.h.tmp ${i}.h
.endfor

VNODE_IF_AWK=	${FBSD}/tools/vnode_if.awk ${FBSD}/kern/vnode_if.src
vnode_if.h: ${FBSD}/kern/vnode_if.src ${FBSD}/tools/vnode_if.awk
	${TOOL_AWK} -f ${VNODE_IF_AWK} -h
vnode_if_newproto.h: ${FBSD}/kern/vnode_if.src ${FBSD}/tools/vnode_if.awk
	${TOOL_AWK} -f ${VNODE_IF_AWK} -p
vnode_if_typedef.h: ${FBSD}/kern/vnode_if.src ${FBSD}/tools/vnode_if.awk
	${TOOL_AWK} -f ${VNODE_IF_AWK} -q

.include <bsd.lib.mk>
