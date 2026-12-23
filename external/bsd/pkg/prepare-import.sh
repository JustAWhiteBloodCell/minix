#!/bin/sh
#
# Import a release of pkg(8) from https://github.com/freebsd/pkg into dist/:
#
#	sh prepare-import.sh DIRECTORY-OF-THE-RELEASE
#
# dist/ has the files that MINIX builds, with the changes for MINIX-CS from
# harness/pkg/minix-cs.patch. The build host uses the same release and the
# same patch (harness/pkg/Containerfile): change the version there too.
#
# Then do these steps by hand:
# - Compare include/pkg_config.h, pkg.h and pkg_repos.h with the files that
#   the configure script makes. libpkg/pkg.h.in gives pkg.h.
# - Compare the SRCS and CPPFLAGS of each makefile with Makefile.in of the
#   release, and update the set lists for new manual pages.

set -e

cd "$(dirname "$0")"
rel=$1
[ -f "$rel/libpkg/pkg.h.in" ] || {
	echo "usage: sh prepare-import.sh DIRECTORY-OF-THE-RELEASE" >&2
	exit 1
}

rm -rf dist
mkdir -p dist/external/libecc dist/external/libder dist/external/libucl \
	dist/external/lua dist/docs
cp "$rel/COPYING" "$rel/AUTHORS" "$rel/README.md" "$rel/NEWS" dist/
cp "$rel"/docs/*.[58] dist/docs/
cp -r "$rel/compat" "$rel/libpkg" "$rel/src" dist/
for d in blake2 fetch include linenoise picosat sqlite uthash yxml; do
	cp -r "$rel/external/$d" dist/external/
done
cp "$rel/external/libecc/"*.[ch] "$rel/external/libecc/LICENSE" \
	dist/external/libecc/
cp -r "$rel/external/libecc/include" "$rel/external/libecc/src" \
	dist/external/libecc/
rm -rf dist/external/libecc/src/tests dist/external/libecc/src/examples \
	dist/external/libecc/src/wycheproof_tests
cp -r "$rel/external/libder/libder" "$rel/external/libder/LICENSE" dist/external/libder/
for d in include klib src uthash COPYING; do
	cp -r "$rel/external/libucl/$d" dist/external/libucl/
done
cp -r "$rel/external/lua/src" dist/external/lua/
find dist \( -name 'Makefile*' -o -name '*.mk' -o -name CMakeLists.txt \
	-o -name '.git*' -o -name '.cirrus*' \) -exec rm -rf {} +
patch -s -p1 -d dist < ../../../harness/pkg/minix-cs.patch
find dist -name '*.orig' -exec rm {} +
