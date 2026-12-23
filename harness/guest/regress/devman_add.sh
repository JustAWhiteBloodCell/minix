#!/bin/sh
# Start the test service devman_add_srv with RS. The service adds the device
# "mxhtest" to the device tree of devman. Check that the device and its
# attributes are in /sys/devices, that devman sent one reply only, that
# devman refuses a bind request that does not come from RS, that devman
# refuses requests about the device of another process (the node "pci0" of
# the PCI server), and that the device goes away when the service stops.
# DEVMAN_SET_DRIVER is asynchronous: for that request, the script checks
# that the driver of "pci0" did not change.
#
# devmand reads the events of devman. The boot scripts start devmand, and
# devmand must continue to run after it writes a warning about the device
# (devmand knows only USB devices). The warning goes to syslog: the standard
# output of the boot scripts is a pipe that closes when the scripts end.
cc -static -D_MINIX_SYSTEM=1 -o devman_add_srv devman_add_srv.c -lsys || exit 1
out="$PWD/devman_add.out"
dev=/sys/devices/mxhtest
devmand_pid() {
	ps ax | awk '$5 == "devmand" || $NF == "devmand" { print $1; exit }'
}
pid=$(devmand_pid)
rm -f "$out"
: > "$out"
chmod 666 "$out"
other=$(cat /sys/devices/pci0/devman_id 2>/dev/null)
if [ -z "$other" ]; then
	echo "FAIL /sys/devices/pci0 is not there"; exit 1
fi
other_driver=$(cat /sys/devices/pci0/driver)
minix-service up "$PWD/devman_add_srv" -args "$out $other" \
	-config "$PWD/devman_add_srv.conf" || exit 1
i=0
while ! grep -q -e driver -e FAIL "$out" && [ $i -lt 10 ]; do
	sleep 1; i=$((i+1))
done
sleep 1
fail=0
id=$(sed -n 's/^added //p' "$out")
if [ -z "$id" ]; then
	echo "FAIL the service added no device"; fail=1
elif [ ! -d $dev ]; then
	echo "FAIL $dev is not there after DEVMAN_ADD_DEV"; fail=1
else
	test "$(cat $dev/devman_id)" = "$id" ||
	    { echo "FAIL devman_id is not $id"; fail=1; }
	test "$(cat $dev/mxhattr)" = mxhvalue ||
	    { echo "FAIL the attribute mxhattr is not mxhvalue"; fail=1; }
fi
grep -q "^bind EPERM" "$out" ||
    { echo "FAIL devman did not reply EPERM to DEVMAN_BIND"; fail=1; }
grep -q "^del EPERM" "$out" ||
    { echo "FAIL devman deleted the device of another process"; fail=1; }
grep -q "^driver sent" "$out" ||
    { echo "FAIL the service did not send DEVMAN_SET_DRIVER"; fail=1; }
test "$(cat /sys/devices/pci0/driver)" = "$other_driver" ||
    { echo "FAIL devman set the driver of the device of another process"
      fail=1; }
test -d /sys/devices/pci0 ||
    { echo "FAIL /sys/devices/pci0 is not there after the test"; fail=1; }
minix-service down devman_add_srv
sleep 1
if [ -d $dev ]; then
	echo "FAIL $dev is there after DEVMAN_DEL_DEV"; fail=1
fi
if grep FAIL "$out"; then fail=1; fi
if [ -n "$pid" ]; then
	sleep 1
	kill -0 "$pid" 2>/dev/null ||
	    { echo "FAIL devmand (pid $pid) stopped after the events"; fail=1; }
	grep "devmand.*mxhtest" /var/log/messages > /dev/null ||
	    { echo "FAIL the warning of devmand is not in syslog"; fail=1; }
else
	echo "FAIL devmand does not run"; fail=1
fi
test $fail = 0 && echo ok
exit $fail
