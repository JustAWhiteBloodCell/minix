#!/bin/sh
# Run uds_exit (see uds_exit.c) and start the daemons again that lose their
# sockets when the service "uds" stops:
#   syslogd  later checks read the system log.
#   dhcpcd   accept() on its control socket fails and select() reports the socket
#            again at once, thus dhcpcd uses a CPU all the time. Then
#            sched_spread fails.
# Usage: uds_exit.sh calls | exits
./uds_exit "$1"
status=$?
if ! rc-service syslogd restart >/dev/null 2>&1; then
	echo "FAIL: syslogd did not start"
	exit 1
fi
if ! rc-service networking restart >/dev/null 2>&1; then
	echo "FAIL: the network did not start"
	exit 1
fi
logger uds_exit_check
n=0
while ! grep -q uds_exit_check /var/log/messages && [ $n -lt 5 ]; do
	sleep 1
	n=$((n+1))
done
if ! grep -q uds_exit_check /var/log/messages; then
	echo "FAIL: syslogd does not get messages"
	exit 1
fi
exit $status
