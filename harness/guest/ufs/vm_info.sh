#!/bin/sh
# The buffer cache of the UFS service must not ask VM for the memory
# statistics (VM_INFO) for each new buffer.
#
# Root cause: fbsdvfs_host_mem_low() sent VM_INFO for each new block of
# memory of the cache, and VM counted the free pages over all the memory for
# each request. UFS wrote 3.6 MB/s with 3.5 GB of memory. The cache now asks
# again only when it has used a budget that the last answer gave, or after a
# tenth of a second.
#
# The check writes 64 MB to a new UFS file system and counts the VM_INFO
# messages of the UFS services with DTrace. A file system with 32 KB blocks
# needs more than 2000 new buffers for 64 MB.
VM_INFO=$((0xc00 + 40))
dd if=/dev/zero of=/usr/vm_info.img bs=1m count=96 2>/dev/null || exit 1
vnconfig vnd0 /usr/vm_info.img || exit 1
trap 'umount /mnt/vm_info 2>/dev/null; vnconfig -u vnd0; rm -f /usr/vm_info.img /tmp/vm_info.d' EXIT
newfs /dev/vnd0 >/dev/null && mkdir -p /mnt/vm_info &&
    mount -t ufs /dev/vnd0 /mnt/vm_info || exit 1
# A background job of sh ignores SIGINT: DTrace stops by itself.
dtrace -q -o /tmp/vm_info.d -n "ipc:::send /execname == \"ufs\" &&
    arg2 == $VM_INFO/ { n++; } tick-40s { printf(\"vm_info %d\\n\", n);
    exit(0); }" &
pid=$!
sleep 3
dd if=/dev/zero of=/mnt/vm_info/big bs=64k count=1024 2>/dev/null && sync
wait $pid
n=$(awk '/^vm_info/ { print $2 }' /tmp/vm_info.d)
if [ -z "$n" ]; then
	echo "FAIL: DTrace gave no count"
	cat /tmp/vm_info.d
	exit 1
fi
if [ "$n" -gt 200 ]; then
	echo "FAIL: the UFS service sent $n VM_INFO requests for a write of 64 MB"
	exit 1
fi
echo "PASS: $n VM_INFO requests for a write of 64 MB"
