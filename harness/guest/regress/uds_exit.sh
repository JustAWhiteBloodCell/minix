#!/bin/sh
# Run uds_exit (see uds_exit.c) and start syslogd again: it loses its socket
# when the service "uds" stops, and later checks read the system log. dhcpcd
# makes a new control socket itself (dhcpcd_socket.c).
# Usage: uds_exit.sh calls | exits
./uds_exit "$1"
status=$?
if ! rc-service syslogd restart >/dev/null 2>&1; then
	echo "FAIL: syslogd did not start"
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
