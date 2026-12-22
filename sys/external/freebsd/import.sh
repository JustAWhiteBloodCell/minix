#!/bin/sh
#
# Copy the FreeBSD files that MINIX-CS uses from a FreeBSD source tree.
#
# Usage: import.sh FREEBSD_SRC [DIR]
#
# FREEBSD_SRC is a checkout of the FreeBSD source tree (freebsd-src) at
# the version that VERSION gives. The script copies each file of FILES
# and FILES.fs from FREEBSD_SRC to the same path below this directory. To
# add a file, add its path to one of them and run the script again. With DIR
# (for example external/bsd/ufs/dist), the script uses DIR and its FILES, not
# this directory.
set -e

src=$1
dir=${2:-$(dirname "$0")}
if [ -z "$src" ] || [ ! -d "$src/sys/kern" ]; then
	echo "usage: $0 FREEBSD_SRC [DIR]" >&2
	exit 1
fi

cat "$dir"/FILES* | while read -r f; do
	case $f in
	''|'#'*) continue ;;
	esac
	mkdir -p "$dir/$(dirname "$f")"
	cp "$src/$f" "$dir/$f"
done
