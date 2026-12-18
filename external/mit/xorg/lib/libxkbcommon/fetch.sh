#!/bin/sh

# Fetch libxkbcommon, check it against distinfo, and extract it into dist.

echo $0
cd `dirname $0`

VERSION=0.5.0
TARBALL=libxkbcommon-${VERSION}.tar.xz
URL=https://xkbcommon.org/download/${TARBALL}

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
	rm -rf libxkbcommon-${VERSION}
	# -m: the files get the time of the extraction, thus make builds
	# the objects again after a change of the version.
	xz -dc ${TARBALL} | tar -m -xf - || exit 1
	mv libxkbcommon-${VERSION} dist
	printf '%s\n' dist ${TARBALL} > .gitignore
fi
