#!/bin/sh
# Checks dump(8) and restore(8) of FreeBSD: a full dump of a UFS file system
# to a file, a level 1 dump of the changes, and a restore of both into a new
# file system. The restored tree must be the same as the original: names,
# data, modes, owners, links, symbolic links and holes. Then restore -t lists
# the dump. The dump of the root file system checks that dump reads a mounted
# UFS root.
# dump -a writes to a file without the tape length of 2300 feet.
. ./lib.sh
disk 64

# The tree in $M.
make_tree() {
	mkdir -p $M/a/b/c $M/empty
	echo one >$M/a/f1
	dd if=/dev/urandom of=$M/a/b/rand bs=65536 count=8 2>/dev/null
	dd if=/dev/urandom of=$M/a/b/hole bs=4096 count=1 seek=1000 \
	    2>/dev/null
	ln $M/a/f1 $M/a/b/c/link
	ln -s ../f1 $M/a/b/sym
	chmod 4751 $M/a/f1
	chown 5:6 $M/a/b/rand
	mkfifo $M/a/fifo
}

# A listing of the tree in $1 to compare: type, mode, owner, links, size and
# the checksum of each file.
list_tree() {
	(cd $1 && find . -name .snap -prune -o -print | sort | while read -r f; do
		ls -ld "$f" | awk '{ print $1, $2, $3, $4, $5 }'
		[ -f "$f" ] && [ ! -h "$f" ] && cksum <"$f"
		[ -h "$f" ] && readlink "$f"
		echo "$f"
	done)
}

run newfs /dev/vnd0
mnt
make_tree
run umount $M
dump -0 -a -u -f $D/level0 /dev/vnd0 >$D/out 2>&1 || {
	FAIL "dump -0: status $?"; cat $D/out; }
grep -q "DUMP IS DONE" $D/out || { FAIL "dump -0 is not done"; cat $D/out; }

mnt
echo two >$M/a/f2
rm $M/a/b/rand
run umount $M
dump -1 -a -u -f $D/level1 /dev/vnd0 >$D/out 2>&1 || {
	FAIL "dump -1: status $?"; cat $D/out; }
grep -Eq "^/dev/vnd0 +1 " /etc/dumpdates || FAIL "dump -u: no level 1 in /etc/dumpdates"

mnt
list_tree $M >$D/orig
run umount $M

# Restore both levels into a new file system.
run newfs /dev/vnd0
mnt
(cd $M && restore -r -f $D/level0 && restore -r -f $D/level1) >$D/out 2>&1 ||
    { FAIL "restore -r: status $?"; cat $D/out; }
rm -f $M/restoresymtable
list_tree $M >$D/new
cmp -s $D/orig $D/new || { FAIL "the restored tree is different"; \
    diff $D/orig $D/new; }
# The file of 4 MB has one block of data: restore must keep the hole.
blocks=`ls -s $M/a/b/hole | awk '{ print $1 }'`
[ "$blocks" -lt 1000 ] || FAIL "restore: the hole has $blocks blocks"
unmount_check

restore -t -f $D/level0 >$D/out 2>&1 || FAIL "restore -t: status $?"
grep -q "a/b/sym" $D/out || { FAIL "restore -t does not list a/b/sym"; cat $D/out; }

# A dump of the mounted UFS root file system to /dev/null.
root=`mount | awk '$3 == "/" && $5 == "ufs" { print $1 }'`
if [ -n "$root" ]; then
	dump -0 -a -f /dev/null $root >$D/out 2>&1 || {
		FAIL "dump of the root $root: status $?"; cat $D/out; }
fi
grep -v '^/dev/vnd0 ' /etc/dumpdates >$D/dumpdates
cat $D/dumpdates >/etc/dumpdates
exit $fail
