#!/bin/sh
#
# freebsd-pkg: pkg of FreeBSD for the FreeBSD packages in /compat/freebsd.
# The arguments are those of pkg(8), for example "freebsd-pkg install jq".
#
# The first call installs pkg in /compat/freebsd with the bootstrap program
# of FreeBSD (/compat/freebsd/usr/sbin/pkg). It gets pkg from pkg.FreeBSD.org
# and checks its signature with the keys of FreeBSD. Then pkg-static of
# FreeBSD runs on the FreeBSD compatibility layer, with /compat/freebsd as
# its root. The configuration is /compat/freebsd/usr/local/etc/pkg.conf.

R=/compat/freebsd
ABI="-o ABI=FreeBSD:15:amd64 -o OSVERSION=1502000"
export PKG_DBDIR=$R/usr/local/var/db/pkg
export PKG_CACHEDIR=$R/usr/local/var/cache/pkg
export SSL_CA_CERT_FILE=$R/etc/ssl/cert.pem
# pkg needs free space of two times the catalogue: /tmp is small.
export TMPDIR=${TMPDIR:-/usr/tmp}

if [ ! -d $R/etc/pkg ]; then
	echo "freebsd-pkg: $R has no FreeBSD run time: pkg install freebsd-runtime" >&2
	exit 1
fi

if [ ! -x $R/usr/local/sbin/pkg-static ]; then
	echo "freebsd-pkg: installing the FreeBSD pkg in $R"
	ASSUME_ALWAYS_YES=yes $R/usr/sbin/pkg bootstrap -y || exit 1
fi

exec $R/usr/local/sbin/pkg-static -r $R $ABI "$@"
