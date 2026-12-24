.include <bsd.own.mk>

.if ${MACHINE_ARCH} == "earm"
SUBDIR+=	gpio
.endif # ${MACHINE_ARCH} == "earm"

SUBDIR+=	dtrace
SUBDIR+=	eventfd
SUBDIR+=	log
SUBDIR+=	mqueue
SUBDIR+=	random

.include <bsd.subdir.mk>
