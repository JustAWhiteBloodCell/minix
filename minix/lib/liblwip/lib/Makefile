
.include <bsd.own.mk>

DISTDIR=	${NETBSDSRCDIR}/minix/lib/liblwip/dist
SRCDIR=		${DISTDIR}/src

LIB=lwip

.PATH:		${SRCDIR}/core ${SRCDIR}/core/ipv4 ${SRCDIR}/core/ipv6
.include	"${.CURDIR}/core/Makefile.inc"

.PATH:		${SRCDIR}/netif
.include	"${.CURDIR}/netif/Makefile.inc"

CPPFLAGS+=	-D_MINIX_SYSTEM
CPPFLAGS+=	-I${SRCDIR}/include -I${.CURDIR}
CPPFLAGS+=	-Wno-empty-body

# nd6.c defines a variable that only the router solicitation code uses, and
# LWIP_IPV6_SEND_ROUTER_SOLICIT is off.
COPTS.nd6.c+=	-Wno-unused-variable

WARNS?= 5

.include <bsd.lib.mk>
