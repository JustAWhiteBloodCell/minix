# LinuxKPI: the Linux kernel programming interface of FreeBSD, for driver
# processes (docs/device-model.md). The library is the LinuxKPI part of the
# FreeBSD kernel (sys/compat/linuxkpi), compiled as a FreeBSD kernel module
# on libfbsdkpi. linux_nofs.c has the parts that MINIX-CS does not have
# (debugfs, ACPI notifiers).
#
# Programs that use the library link with -llinuxkpi -lfbsdkpi -lpthread.
# Compile Linux code with the flags of LINUXKPI_CPPFLAGS, with the installed
# path /usr/include/fbsdkpi in place of FBSDKPI_INCDIR and ${FBSD}.

FBSD=	${NETBSDSRCDIR}/sys/external/freebsd/sys
LKPI=	${FBSD}/compat/linuxkpi

LIB=	linuxkpi

.PATH:	${LKPI}/common/src

SRCS=	linux_compat.c linux_current.c linux_devres.c linux_dmi.c \
	linux_domain.c linux_eventfd.c linux_firmware.c linux_folio.c \
	linux_fpu.c \
	linux_hrtimer.c linux_i2c.c linux_i2cbb.c linux_idr.c \
	linux_interrupt.c linux_kmod.c linux_kobject.c linux_kthread.c \
	linux_lock.c linux_nofs.c linux_page.c linux_pci.c linux_radix.c \
	linux_rcu.c linux_schedule.c linux_seq_buf.c linux_seq_file.c \
	linux_shmemfs.c linux_shrinker.c linux_simple_attr.c linux_slab.c \
	linux_tasklet.c linux_work.c linux_xarray.c

# The FreeBSD headers and the generated headers come from libfbsdkpi, in
# the destination directory of the build. The LinuxKPI headers include
# each other with their paths in the FreeBSD tree (compat/linuxkpi/...).
FBSDKPI_INCDIR=	${DESTDIR}/usr/include/fbsdkpi
LINUXKPI_CPPFLAGS= -nostdinc -ffreestanding -D__FreeBSD__=15 -D_KERNEL \
		-DKLD_MODULE -DINVARIANT_SUPPORT \
		-include ${FBSDKPI_INCDIR}/fbsdkpi_rename.h \
		-I${LKPI}/common/include -I${LKPI}/dummy/include \
		-include ${LKPI}/common/include/linux/kconfig.h \
		-I${FBSDKPI_INCDIR} -I${FBSD}
CPPFLAGS+=	${LINUXKPI_CPPFLAGS}
# Warnings in the FreeBSD files do not stop the build: these files are not
# changed for MINIX-CS.
COPTS+=		-Wno-error

# The headers, in /usr/include/fbsdkpi/compat/linuxkpi with their paths in
# the FreeBSD tree.
LINUXKPI_INCSDIR= /usr/include/fbsdkpi/compat/linuxkpi
LKPI_HDRS!=	sed -n 's,^sys/compat/linuxkpi/\(.*/include/.*\.h\)$$,\1,p' \
		    ${FBSD}/../FILES
.for h in ${LKPI_HDRS}
INCS+=		${LKPI}/${h}
INCSDIR_${LKPI:C,/,_,g}_${h:C,/,_,g}= ${LINUXKPI_INCSDIR}/${h:H}
INCSNAME_${LKPI:C,/,_,g}_${h:C,/,_,g}= ${h:T}
.endfor
INCSDIR=	${LINUXKPI_INCSDIR}

.include <bsd.lib.mk>
