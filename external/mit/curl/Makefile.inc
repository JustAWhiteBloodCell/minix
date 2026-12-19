# Common settings for the curl reachover build.

CURLDIST=	${NETBSDSRCDIR}/external/mit/curl/dist

CPPFLAGS+=	-DHAVE_CONFIG_H
CPPFLAGS+=	-I${NETBSDSRCDIR}/external/mit/curl/include
CPPFLAGS+=	-I${CURLDIST}/include -I${CURLDIST}/lib
