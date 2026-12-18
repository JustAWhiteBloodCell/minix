#!/bin/sh

# Fetch the xcb-util packages of X.Org, check them against distinfo, and
# extract each package into a directory of dist:
#   dist/util        xcb-util (atom, aux, event)
#   dist/image       xcb-util-image
#   dist/keysyms     xcb-util-keysyms
#   dist/renderutil  xcb-util-renderutil
#   dist/wm          xcb-util-wm (icccm, ewmh)

echo $0
cd `dirname $0`

SITE=https://xorg.freedesktop.org/releases/individual/lib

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

[ -d dist ] && exit 0

rm -rf dist.tmp
mkdir dist.tmp || exit 1
for tarball in `sed -n 's/^SHA256 (\(.*\)) = .*/\1/p' distinfo`; do
	[ -f ${tarball} ] || $FETCH ${tarball} ${SITE}/${tarball} || exit 1
	want=`sed -n "s/^SHA256 (${tarball}) = //p" distinfo`
	if [ "`sha256 ${tarball}`" != "$want" ]; then
		echo "$0: ${tarball}: checksum mismatch" >&2
		rm -f ${tarball}
		exit 1
	fi
	package=${tarball%.tar.xz}
	case ${package} in
	xcb-util-[0-9]*)	dir=util ;;
	*)			dir=`echo ${package} | \
				    sed 's/^xcb-util-\([a-z]*\)-.*/\1/'` ;;
	esac
	# -m: the files get the time of the extraction, thus make builds
	# the objects again after a change of the version.
	(cd dist.tmp && xz -dc ../${tarball} | tar -m -xf - && \
	    mv ${package} ${dir}) || exit 1
done
mv dist.tmp dist
printf '%s\n' dist dist.tmp '*.tar.xz' > .gitignore
