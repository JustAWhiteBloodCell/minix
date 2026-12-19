# The CA certificates of Mozilla, in the format of curl (cacert.pem from
# https://curl.se/docs/caextract.html). They are installed as the default
# CA file of OpenSSL (OPENSSLDIR/cert.pem), so that the programs that use
# OpenSSL can verify the certificates of servers.

.include <bsd.own.mk>

FILES=		cacert.pem
FILESDIR=	/etc/openssl
FILESNAME=	cert.pem
FILESMODE=	444

.include <bsd.prog.mk>
