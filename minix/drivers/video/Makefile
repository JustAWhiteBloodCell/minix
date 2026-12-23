.include <bsd.own.mk>

.if ${MACHINE_ARCH} == "earm" || ${MACHINE_ARCH} == "i386" || \
    ${MACHINE_ARCH} == "x86_64"
SUBDIR+=	fb
.endif

.if ${MACHINE_ARCH} == "x86_64"
SUBDIR+=	bochs i915 i915/firmware
.endif

.if ${MACHINE_ARCH} == "earm"
SUBDIR+=	tda19988
.endif # ${MACHINE_ARCH} == "earm"

.include <bsd.subdir.mk>
