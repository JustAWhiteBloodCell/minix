#!/bin/sh

# Fetch libffi, check it against distinfo, and extract it into dist.

echo $0
cd `dirname $0`

VERSION=3.4.6
TARBALL=libffi-${VERSION}.tar.gz
URL=https://github.com/libffi/libffi/releases/download/v${VERSION}/${TARBALL}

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

if [ ! -d dist ]; then
	[ -f ${TARBALL} ] || $FETCH ${TARBALL} ${URL} || exit 1
	want=`sed -n "s/^SHA256 (${TARBALL}) = //p" distinfo`
	if [ "`sha256 ${TARBALL}`" != "$want" ]; then
		echo "$0: ${TARBALL}: checksum mismatch" >&2
		rm -f ${TARBALL}
		exit 1
	fi
	rm -rf libffi-${VERSION}
	# -m: the files get the time of the extraction, thus make builds
	# the objects again after a change of the version.
	tar -m -xzf ${TARBALL} || exit 1
	mv libffi-${VERSION} dist
	printf '%s\n' dist ${TARBALL} > .gitignore
fi
