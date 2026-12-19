.include <bsd.init.mk>

LIB=		curl

.PATH:		${CURLDIST}/lib
.include "srcs.inc"

CPPFLAGS+=	-DBUILDING_LIBCURL
# Export only the CURL_EXTERN functions of the API.
CFLAGS+=	-fvisibility=hidden

LIBDPLIBS+=	ssl	${NETBSDSRCDIR}/crypto/external/${EXTERNAL_OPENSSL_SUBDIR}/lib/libssl \
		crypto	${NETBSDSRCDIR}/crypto/external/${EXTERNAL_OPENSSL_SUBDIR}/lib/libcrypto \
		pthread	${NETBSDSRCDIR}/lib/libpthread

INCS=		curl.h curlver.h easy.h header.h mprintf.h multi.h \
		options.h stdcheaders.h system.h typecheck-gcc.h urlapi.h \
		websockets.h
INCSDIR=	/usr/include/curl
.PATH:		${CURLDIST}/include/curl

FILES=		libcurl.pc
FILESDIR=	/usr/lib/pkgconfig

.include <bsd.lib.mk>
