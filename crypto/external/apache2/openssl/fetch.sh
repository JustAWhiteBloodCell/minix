#!/bin/sh

# Fetch OpenSSL, check the archive against distinfo, apply the changes of
# NetBSD (patches/netbsd.diff) and extract the source tree into dist.
#
# More than one make job can start this script at the same time. The job
# that makes the directory fetch.lock does the work; the other jobs wait
# until the lock is removed.

cd `dirname $0`

VERSION=3.5.10
TARBALL=openssl-${VERSION}.tar.gz
SITE=https://github.com/openssl/openssl/releases/download/openssl-${VERSION}
BACKUP_SITE=https://www.openssl.org/source

[ -d dist ] && exit 0

if ! mkdir fetch.lock 2>/dev/null; then
	n=0
	while [ -d fetch.lock ] && [ $n -lt 900 ]; do
		sleep 1
		n=$((n + 1))
	done
	[ -d dist ] && exit 0
	echo "$0: no dist after the wait for fetch.lock" >&2
	exit 1
fi
trap 'rm -rf work fetch.lock' EXIT

FETCH="ftp -o"
if which curl >/dev/null 2>&1; then
	FETCH="curl -f -L -s -o"
fi

sha256() {
	if which sha256sum >/dev/null 2>&1; then
		sha256sum "$1" | cut -d ' ' -f 1
	else
		cksum -a sha256 -n "$1" | cut -d ' ' -f 1
	fi
}

want=`sed -n "s/^SHA256 (${TARBALL}) = //p" distinfo`
if [ ! -f ${TARBALL} ] || [ "`sha256 ${TARBALL}`" != "$want" ]; then
	tmp=${TARBALL}.$$
	$FETCH $tmp ${SITE}/${TARBALL} || $FETCH $tmp ${BACKUP_SITE}/${TARBALL} ||
	    { rm -f $tmp; exit 1; }
	if [ "`sha256 $tmp`" != "$want" ]; then
		echo "$0: ${TARBALL}: checksum mismatch" >&2
		rm -f $tmp
		exit 1
	fi
	mv -f $tmp ${TARBALL}
fi

work=work
rm -rf $work
mkdir $work || exit 1
# -m: the files get the time of the extraction, thus make builds the
# objects again after a change of the version.
(cd $work && tar -m -xzf ../${TARBALL}) || exit 1
(cd $work/openssl-${VERSION} && patch -s -p1) < patches/netbsd.diff || exit 1
# The test programs of other projects are not used by the build.
(cd $work/openssl-${VERSION} && rm -rf cloudflare-quiche fuzz/corpora \
    oqs-provider pkcs11-provider python-ecdsa tlsfuzzer tlslite-ng wycheproof)
mv $work/openssl-${VERSION} dist || exit 1
printf '%s\n' dist ${TARBALL} 'openssl-*.tar.gz.*' work fetch.lock > .gitignore
