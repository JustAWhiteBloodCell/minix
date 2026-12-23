# The firmware of the display microcontroller (DMC) of Intel GPUs, for the
# i915 service. i915 reads it from /lib/firmware/i915 (firmware(9) of the
# FreeBSD driver shim). See README.
FILES=		kbl_dmc_ver1_04.bin skl_dmc_ver1_27.bin
FILESDIR=	/lib/firmware/i915
FILESMODE=	444

.include <bsd.files.mk>
.include <bsd.prog.mk>
