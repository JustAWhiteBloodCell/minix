# Makefile for the USB 3 host controller driver (xhci)
PROG=	xhci
SRCS=	xhci.c hid.c

DPADD+=	${LIBINPUTDRIVER} ${LIBSYS}
LDADD+=	-linputdriver -lsys

.include <minix.service.mk>
