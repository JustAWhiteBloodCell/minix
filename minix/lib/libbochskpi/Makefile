# The KMS driver for the Bochs display of QEMU (bochs_drv.c), for the
# bochs driver process. The driver is Linux code on the DRM core of
# drm-kmod (libdrmkpi) and LinuxKPI.
#
# Programs that use the library link with -lbochskpi -ldrmkpi -llinuxkpi
# -lfbsdkpi -lchardriver -lsys -lpthread.

FBSD=	${NETBSDSRCDIR}/sys/external/freebsd/sys
LKPI=	${FBSD}/compat/linuxkpi
DRMKMOD= ${NETBSDSRCDIR}/sys/external/drm-kmod

LIB=	bochskpi
SRCS=	bochs_drv.c

# The flags of libdrmkpi.
FBSDKPI_INCDIR=	${DESTDIR}/usr/include/fbsdkpi
LIBDRMKPI=	${NETBSDSRCDIR}/minix/lib/libdrmkpi
CPPFLAGS+=	-nostdinc -ffreestanding -D__FreeBSD__=15 -D_KERNEL \
		-DKLD_MODULE -DINVARIANT_SUPPORT \
		-include ${FBSDKPI_INCDIR}/fbsdkpi_rename.h \
		-I${LIBDRMKPI}/include \
		-I${DRMKMOD}/linuxkpi/gplv2/include \
		-I${DRMKMOD}/linuxkpi/bsd/include \
		-I${LKPI}/common/include -I${LKPI}/dummy/include \
		-include ${LKPI}/common/include/linux/kconfig.h \
		-include ${LKPI}/common/include/linux/compiler_types.h \
		-include ${LIBDRMKPI}/include/drmkpi_config.h \
		-I${DRMKMOD}/include -I${DRMKMOD}/include/drm \
		-I${DRMKMOD}/include/uapi -I${DRMKMOD}/drivers/gpu \
		-I${FBSDKPI_INCDIR} -I${FBSD} \
		'-DKBUILD_MODNAME="bochs"' '-DLINUXKPI_PARAM_PREFIX=bochs_' \
		-DDRM_SYSCTL_PARAM_PREFIX=_bochs
# The LinuxKPI headers have warnings that do not stop the build.
COPTS+=		-Wno-error -Wno-format -Wno-gnu-pointer-arith -Wno-pointer-sign \
		-Wno-cast-qual -Wno-missing-prototypes -Wno-pointer-arith

.include <bsd.lib.mk>
