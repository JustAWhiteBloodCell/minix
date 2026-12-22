#!/bin/sh
# Check the temporary file of mail(1).
#
# mail is set-user-ID root. Root cause of the issue: it made a name in /tmp
# with mktemp(3), and later opened that name with fopen(3). fopen follows a
# link that another user made, and it makes a file that all users can read
# (mode 644). mkstemp(3) makes a new file with the mode 600.
#
# mail writes the letters that stay to the temporary file, and then waits for
# the lock of the maildrop. The script makes the lock first, so that the file
# stays in /tmp for some seconds. The maildrop of root is put back at the end.

box=/var/mail/root
lock=$box.lock
save=/tmp/mxh_mailbox
failures=0

fail() {
	echo "FAIL: $*"
	failures=$((failures + 1))
}
cleanup() {
	rm -f $lock $box
	if [ -f $save ]; then mv $save $box; fi
}

if [ -e $lock ]; then echo "FAIL: $lock is there"; exit 1; fi
rm -f /tmp/mail?????? $save
if [ -f $box ]; then mv $box $save || exit 1; fi
trap cleanup EXIT

umask 077
printf 'From a Mon Dec 21 12:00:00 2026\n\none\n' > $box
printf 'From b Mon Dec 21 12:00:01 2026\n\ntwo\n' >> $box

# Delete the last letter while the maildrop has a lock.
: > $lock
printf 'd\nq\n' | mail > /dev/null 2>&1 &
pid=$!
sleep 2
file=$(ls /tmp/mail?????? 2>/dev/null)
if [ -z "$file" ]; then
	fail "mail has no temporary file while it waits for the lock"
else
	mode=$(stat -f %Lp $file)
	test "$mode" = 600 || fail "the temporary file has the mode $mode"
fi
wait $pid
if ls /tmp/mail?????? >/dev/null 2>&1; then
	fail "the temporary file stays in /tmp when the lock does not go away"
	rm -f /tmp/mail??????
fi
grep -q two $box || fail "the maildrop changed without the lock"

# The same without a lock: the first letter stays, and the last goes away.
rm -f $lock
printf 'd\nq\n' | mail > /dev/null 2>&1
grep -q one $box || fail "mail lost the letter that stays"
if grep -q two $box; then fail "mail did not delete the letter"; fi

# mail copies a letter from a pipe for more than one user to such a file.
echo three | mail root mxh_no_such_user > /dev/null 2>&1
grep -q three $box || fail "mail did not deliver a letter from a pipe"
if ls /tmp/mail?????? >/dev/null 2>&1; then
	fail "a temporary file stays in /tmp"
fi

test $failures = 0 && echo ok
test $failures = 0
