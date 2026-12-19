#!/bin/sh
#
# Copy the drm-kmod files that MINIX-CS uses from a drm-kmod checkout.
#
# Usage: import.sh DRM_KMOD_SRC
#
# DRM_KMOD_SRC is a checkout of drm-kmod (https://github.com/freebsd/drm-kmod)
# at the version that VERSION gives. The script copies each file of FILES
# from DRM_KMOD_SRC to the same path below this directory. The drivers for
# AMD GPUs (amdgpu, radeon) are not in FILES. To add a file, add its path
# to FILES and run the script again.
set -e

src=$1
dir=$(cd "$(dirname "$0")" && pwd)
if [ -z "$src" ] || [ ! -d "$src/drivers/gpu/drm" ]; then
	echo "usage: $0 DRM_KMOD_SRC" >&2
	exit 1
fi

while read -r f; do
	case $f in
	''|'#'*) continue ;;
	esac
	mkdir -p "$dir/$(dirname "$f")"
	cp "$src/$f" "$dir/$f"
done < "$dir/FILES"
