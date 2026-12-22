# Makefile for the USB 3 host controller driver (xhci)
PROG=	xhci
SRCS=	xhci.c hid.c server.c

DPADD+=	${LIBINPUTDRIVER} ${LIBDEVMAN} ${LIBSYS}
LDADD+=	-linputdriver -ldevman -lsys

.include <minix.service.mk>
