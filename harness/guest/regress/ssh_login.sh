#!/bin/sh
# ssh logs in to sshd on the loopback interface with a key, runs a
# command, and scp copies a file. OpenRC starts sshd at boot
# (/etc/init.d/sshd), and the service makes the host keys.
#
# Root cause of the check: the base system did not have OpenSSH. The
# check also shows the system support that sshd uses: the privilege
# separation (file descriptors that pass on UNIX sockets), pseudo
# terminals and ppoll.

d=/tmp/ssh_login
rm -rf $d
mkdir -p $d
fail=0
opts="-o BatchMode=yes -o StrictHostKeyChecking=no \
    -o UserKnownHostsFile=$d/known_hosts -o ConnectTimeout=20 -i $d/id"

if ! rc-service sshd status >/dev/null 2>&1; then
	echo "FAIL: the sshd service does not run"
	exit 1
fi
ssh-keygen -q -t ed25519 -N '' -f $d/id || { echo "FAIL: ssh-keygen"; exit 1; }
mkdir -p /root/.ssh
chmod 700 /root/.ssh
cp /root/.ssh/authorized_keys $d/authorized_keys.saved 2>/dev/null
cat $d/id.pub >> /root/.ssh/authorized_keys
chmod 600 /root/.ssh/authorized_keys

out=$(ssh $opts root@127.0.0.1 'echo hello from $(uname -s)' 2>$d/err)
if [ "$out" != "hello from Minix" ]; then
	echo "FAIL: ssh gave \"$out\""
	cat $d/err
	fail=1
fi

# A command with a pseudo terminal (-tt).
out=$(ssh -tt $opts root@127.0.0.1 'tty' 2>$d/err | tr -d '\r')
case "$out" in
/dev/ttyp*|/dev/pts/*) ;;
*)	echo "FAIL: ssh -tt gave the terminal \"$out\""
	cat $d/err
	fail=1 ;;
esac

dd if=/dev/urandom of=$d/data bs=1k count=256 2>/dev/null
if ! scp -q $opts $d/data root@127.0.0.1:$d/copy 2>$d/err ||
    ! cmp -s $d/data $d/copy; then
	echo "FAIL: scp did not copy the file"
	cat $d/err
	fail=1
fi

if [ -f $d/authorized_keys.saved ]; then
	cp $d/authorized_keys.saved /root/.ssh/authorized_keys
else
	rm -f /root/.ssh/authorized_keys
fi
exit $fail
