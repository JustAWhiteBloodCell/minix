#!/bin/sh
# Check the event device of devman (/dev/devctl), and that devmand reads it.
#
# devmand reads the device and waits in read(2) until an event comes: when
# no device changes, devmand uses no CPU time. Then the script stops
# devmand, and devctl.c reads the events itself while the test service
# devman_add_srv adds and removes a device. At the end, the script starts
# devmand again, as /etc/rc.minix does.
cc -o devctl devctl.c || exit 1
cc -static -D_MINIX_SYSTEM=1 -o devman_add_srv devman_add_srv.c -lsys || exit 1
fail=0

devmand_pid() {
	ps ax | awk '$5 == "devmand" { print $1; exit }'
}
cycles() {
	awk '{ print $10 }' /proc/$1/psinfo
}

pid=$(devmand_pid)
if [ -z "$pid" ]; then
	echo "FAIL devmand does not run"
	exit 1
fi
c1=$(cycles $pid)
sleep 5
c2=$(cycles $pid)
used=$((c2 - c1))
if [ $used -gt 500000 ]; then
	echo "FAIL devmand uses $used cycles in 5 s without events"
	fail=1
fi

kill -INT $pid
i=0
while kill -0 $pid 2>/dev/null && [ $i -lt 10 ]; do sleep 1; i=$((i+1)); done

out="$PWD/devman_add.out"
rm -f "$out" devctl.out
: > "$out"
chmod 666 "$out"
./devctl > devctl.out 2>&1 &
tool=$!
i=0
while ! grep -q -e ready -e FAIL devctl.out && [ $i -lt 10 ]; do
	sleep 1; i=$((i+1))
done
minix-service up "$PWD/devman_add_srv" -args "$out" \
	-config "$PWD/devman_add_srv.conf"
sleep 3
minix-service down devman_add_srv
wait $tool || fail=1
cat devctl.out
grep -q FAIL devctl.out && fail=1

rm -f /var/run/devmand.pid
devmand -d /etc/devmand -d /usr/pkg/etc/devmand
sleep 1
if [ -z "$(devmand_pid)" ]; then
	echo "FAIL devmand does not start again"
	fail=1
fi
test $fail = 0 && echo ok
exit $fail
