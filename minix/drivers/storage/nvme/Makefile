# Makefile for the NVM Express driver (nvme)
PROG=	nvme
SRCS=	nvme.c

DPADD+=	${LIBBLOCKDRIVER} ${LIBSYS} ${LIBMTHREAD}
LDADD+=	-lblockdriver -lsys -lmthread

.include <minix.service.mk>
