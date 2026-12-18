#!/bin/sh
# backup(1) copies files whose paths are longer than 255 bytes. backup makes
# the path of each file from the directory and the name. The path buffers
# must hold PATH_MAX bytes, and a path that does not fit gives an error, not
# a path that is cut short.
fail=0
top=/tmp/backup_longpath.$$
rm -rf $top
mkdir -p $top/src

# Four directory levels of 80 bytes: the deepest file path is more than
# 330 bytes long.
seg=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
deep=$seg/$seg/$seg/$seg
mkdir -p $top/src/$deep
echo "deep file" > $top/src/$deep/file
echo "top file" > $top/src/file

backup $top/src $top/dst >$top/out 2>&1
st=$?
if [ $st -ne 0 ]; then
	echo "FAIL: backup exited with $st"
	cat $top/out
	fail=1
fi
for f in file $deep/file; do
	if ! cmp -s $top/src/$f $top/dst/$f; then
		echo "FAIL: backup did not copy a file with a path of" \
		    "$(echo "$top/src/$f" | wc -c) bytes"
		cat $top/out
		fail=1
	fi
done

rm -rf $top
exit $fail
