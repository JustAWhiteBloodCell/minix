#!/bin/sh

# Fetch GNU bash 5.2 and its official patches, check them against
# distinfo, and extract the patched source tree into dist.

echo $0
cd `dirname $0`

VERSION=5.2
TARBALL=bash-${VERSION}.tar.gz
SITE=https://ftp.gnu.org/gnu/bash
BACKUP_SITE=https://ftpmirror.gnu.org/bash
PATCHES=`sed -n 's/^SHA256 (\(bash52-[0-9]*\)) = .*/\1/p' distinfo`

FETCH="ftp -o"
if which curl >/dev/null 2>&1; then
	FETCH="curl -f -L -s -o"
fi

fetch() {
	# fetch FILE PATH: get FILE from the GNU site or its mirror.
	[ -f "$1" ] && return 0
	$FETCH "$1" "${SITE}/$2" || $FETCH "$1" "${BACKUP_SITE}/$2"
}

sha256() {
	if which sha256sum >/dev/null 2>&1; then
		sha256sum "$1" | cut -d ' ' -f 1
	else
		cksum -a sha256 -n "$1" | cut -d ' ' -f 1
	fi
}

if [ ! -d dist ]; then
	fetch ${TARBALL} ${TARBALL} || exit 1
	for p in ${PATCHES}; do
		fetch $p bash-${VERSION}-patches/$p || exit 1
	done

	for f in ${TARBALL} ${PATCHES}; do
		want=`sed -n "s/^SHA256 ($f) = //p" distinfo`
		if [ "`sha256 $f`" != "$want" ]; then
			echo "$0: $f: checksum mismatch" >&2
			rm -f $f
			exit 1
		fi
	done

	rm -rf bash-${VERSION}
	# -m: the files get the time of the extraction, thus make builds
	# the objects again after a change of the version.
	tar -m -xzf ${TARBALL} || exit 1
	for p in ${PATCHES}; do
		(cd bash-${VERSION} && patch -s -p0) < $p || exit 1
	done
	mv bash-${VERSION} dist
	printf '%s\n' dist ${TARBALL} 'bash52-[0-9]*' > .gitignore
fi
