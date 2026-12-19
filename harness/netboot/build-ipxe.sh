#!/bin/sh
# Build the iPXE network boot loader of the harness (mxh build netboot).
# It runs in the build container.
#
#   build-ipxe.sh IPXE_DIR WORK_DIR URL OUT
#
# IPXE_DIR is the iPXE source tree, WORK_DIR a directory for the objects
# of liblzma, URL the address of the boot script (boot.ipxe) on the host,
# and OUT the image to write (ipxe.usb: a USB disk image for a BIOS).
#
# The zbin tool of iPXE needs liblzma, and the container does not have
# it. Thus the script compiles liblzma from the xz sources of the tree.
#
# MINIX has 12 boot modules, and the kernel and the modules each get a
# command line with their URL. iPXE has space for 8 modules and 512
# bytes of command lines: the script makes these limits larger.
set -e
IPXE=$1 WORK=$2 URL=$3 OUT=$4
HERE=$(cd "$(dirname "$0")" && pwd)
XZ=$HERE/../../external/public-domain/xz/dist/src

if [ ! -f "$WORK/lzma/liblzma.a" ]; then
	mkdir -p "$WORK/lzma/include"
	cp "$HERE/lzma-config.h" "$WORK/lzma/config.h"
	I="-I$WORK/lzma -I$XZ/common -I$XZ/liblzma/api"
	for d in common check delta lz lzma rangecoder simple; do
		I="$I -I$XZ/liblzma/$d"
	done
	for f in $XZ/common/tuklib_physmem.c $XZ/common/tuklib_cpucores.c \
	    $XZ/liblzma/check/check.c $XZ/liblzma/check/crc32_table.c \
	    $XZ/liblzma/check/crc64_table.c $XZ/liblzma/check/crc32_fast.c \
	    $XZ/liblzma/check/crc64_fast.c $XZ/liblzma/check/sha256.c \
	    $XZ/liblzma/common/*.c $XZ/liblzma/delta/*.c \
	    $XZ/liblzma/lz/*.c $XZ/liblzma/lzma/*.c \
	    $XZ/liblzma/rangecoder/price_table.c $XZ/liblzma/simple/*.c; do
		case $f in
		*/stream_encoder_mt.c|*/outqueue.c|*/hardware_cputhreads.c)
			continue;;
		esac
		gcc -O2 -std=gnu99 -DHAVE_CONFIG_H -DTUKLIB_SYMBOL_PREFIX=lzma_ \
		    $I -w -c "$f" -o "$WORK/lzma/$(basename "$f" .c).o"
	done
	ar rcs "$WORK/lzma/liblzma.a" "$WORK"/lzma/*.o
	cp -r "$XZ/liblzma/api/lzma.h" "$XZ/liblzma/api/lzma" "$WORK/lzma/include/"
fi

sed -i -e 's/^#define MAX_MODULES 8$/#define MAX_MODULES 32/' \
    -e 's/^#define MB_MAX_CMDLINE 512$/#define MB_MAX_CMDLINE 4096/' \
    "$IPXE/src/arch/x86/image/multiboot.c"

# The embedded script: get an address, then run the boot script of the
# host. Try again until the host answers.
cat > "$WORK/embed.ipxe" <<EOF
#!ipxe
:retry
dhcp || goto wait
chain $URL || goto wait
:wait
echo No boot script at $URL: a new try in 5 seconds.
sleep 5
goto retry
EOF

make -C "$IPXE/src" -j"${JOBS:-8}" bin/ipxe.usb EMBED="$WORK/embed.ipxe" \
    HOST_CFLAGS="-I$WORK/lzma/include" ZBIN_LDFLAGS="$WORK/lzma/liblzma.a"
cp "$IPXE/src/bin/ipxe.usb" "$OUT"
