.include <bsd.init.mk>

PROG=		curl
BINDIR=		/usr/bin

.PATH:		${CURLDIST}/src
.include "srcs.inc"

CPPFLAGS+=	-I${CURLDIST}/src

PROGDPLIBS+=	curl	${NETBSDSRCDIR}/external/mit/curl/lib
# Programs are linked statically: give the libraries that libcurl uses.
DPADD_AFTER+=	${LIBSSL} ${LIBCRYPTO} ${LIBPTHREAD}
LDADD_AFTER+=	-lssl -lcrypto -lpthread

MAN=		curl.1
.PATH:		${CURLDIST}/docs

.include <bsd.prog.mk>
