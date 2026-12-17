PROG =	devman
SRCS =  main.c device.c buf.c bind.c devctl.c

DPADD+=	${LIBVTREEFS} ${LIBFSDRIVER} ${LIBCHARDRIVER} ${LIBSYS}
LDADD+=  -lvtreefs -lfsdriver -lchardriver -lsys

.include <minix.service.mk>
