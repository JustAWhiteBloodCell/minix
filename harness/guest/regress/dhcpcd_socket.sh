#!/bin/sh
# Run dhcpcd_socket (see dhcpcd_socket.c) and start syslogd again: it loses
# its socket when the service "uds" stops, and later checks read the log.
./dhcpcd_socket
status=$?
rc-service syslogd restart >/dev/null 2>&1 || {
	echo "FAIL: syslogd did not start"
	exit 1
}
exit $status
