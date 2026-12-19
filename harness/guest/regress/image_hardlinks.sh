# The hard links of the base system are hard links on the disk of the
# image: the names of a file have one inode, and the data is on the disk
# only once.
#
# Root cause of the issue: mkfs.mfs made a new inode and copied the data
# for each line of the proto file. toproto writes a line for each name
# of a file in the destination directory, thus each hard link of the
# build became a separate copy of the file. The OpenRC helpers in
# /libexec/rc have 55 names for 13 programs and used 18 MB of the 128 MB
# root file system, and links of the threads suite failed with "No space
# left on device" in /tmp.

fail=0

inode()
{
	ls -i "$1" | awk '{ print $1 }'
}

# check FILE LINK...: each LINK must have the inode of FILE.
check()
{
	file=$1
	ino=$(inode "$file")
	shift
	for link in "$@"; do
		if [ "$(inode "$link")" = "$ino" ]; then
			echo "ok: $link is a hard link to $file"
		else
			echo "FAIL: $link has inode $(inode "$link"), $file has inode $ino"
			fail=1
		fi
	done
}

check /bin/test /bin/[
check /libexec/rc/bin/einfo /libexec/rc/bin/ewarn /libexec/rc/bin/eend \
    /libexec/rc/bin/veinfo
check /libexec/rc/sbin/mark_service_started \
    /libexec/rc/sbin/mark_service_stopped /libexec/rc/sbin/mark_service_crashed

exit $fail
