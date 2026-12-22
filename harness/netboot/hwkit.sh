#!/bin/sh
# Compile the guest test programs for a real computer, on the host.
#
# Usage: hwkit.sh OVERLAY [STATE]
#
# The RAM disk of a network boot has only the set minix-base when the
# full RAM disk does not fit in the memory of the computer below 4 GB.
# That set has no C compiler. Thus this script compiles the tools of
# harness/guest/tools and the regression programs of harness/guest/regress
# with the cross compiler and the sysroot of the last amd64 SMP build, as
# static programs. They go to OVERLAY/root/kit. Give OVERLAY to
# "mxh build netboot --overlay". The check of UFS on the RAM disk
# (harness/guest/ufs/ramdisk.sh) and the check of the nvme driver
# (harness/netboot/nvme_read.sh) are scripts and go there too. STATE is the
# state directory (default: .mxh of this checkout). A program that does not compile is skipped
# (system services and programs with more than one source file).
set -e
[ $# -ge 1 ] || { echo "usage: $0 OVERLAY [STATE]" >&2; exit 2; }
top=$(cd "$(dirname "$0")/../.." && pwd)
obj=${2:-$top/.mxh}/obj.amd64-smp
tooldir=$(ls -dt "$obj"/tooldir* | head -1)
cc="$tooldir/bin/x86_64-elf64-minix-clang --sysroot=$obj/destdir.amd64 -O2 -static"
kit=$1/root/kit
mkdir -p "$kit"
ok=0
skipped=
for f in "$top"/harness/guest/tools/*.c "$top"/harness/guest/regress/*.c
do
	n=$(basename "$f" .c)
	if $cc -o "$kit/$n" "$f" -lutil -lpthread > /dev/null 2>&1
	then	ok=$((ok + 1))
	else	skipped="$skipped $n"
	fi
done
cp "$top/harness/guest/ufs/ramdisk.sh" "$kit/ufs_ramdisk.sh"
cp "$top/harness/netboot/nvme_read.sh" "$kit/nvme_read.sh"
echo "hwkit: $ok programs in $kit"
echo "hwkit: not compiled:$skipped"
