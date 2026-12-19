#!/bin/sh
#
# Copy the FreeBSD files that MINIX-CS uses from a FreeBSD source tree.
#
# Usage: import.sh FREEBSD_SRC
#
# FREEBSD_SRC is a checkout of the FreeBSD source tree (freebsd-src) at
# the version that VERSION gives. The script copies each file of FILES
# from FREEBSD_SRC to the same path below this directory. To add a file,
# add its path to FILES and run the script again.
set -e

src=$1
dir=$(cd "$(dirname "$0")" && pwd)
if [ -z "$src" ] || [ ! -d "$src/sys/kern" ]; then
	echo "usage: $0 FREEBSD_SRC" >&2
	exit 1
fi

while read -r f; do
	case $f in
	''|'#'*) continue ;;
	esac
	mkdir -p "$dir/$(dirname "$f")"
	cp "$src/$f" "$dir/$f"
done < "$dir/FILES"
