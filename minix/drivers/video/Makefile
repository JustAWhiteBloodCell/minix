.include <bsd.own.mk>

.if ${MACHINE_ARCH} == "earm" || ${MACHINE_ARCH} == "i386"
SUBDIR+=	fb
.endif

.if ${MACHINE_ARCH} == "earm"
SUBDIR+=	tda19988
.endif # ${MACHINE_ARCH} == "earm"

.include <bsd.subdir.mk>
