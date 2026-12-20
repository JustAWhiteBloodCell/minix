#!/bin/sh
# Start shimlog_drv (shimlog_main.c), a system service with no open file
# descriptors, and look for its line in the kernel log.
marker="shimlog-marker-$$"
if ! minix-service up "$PWD/shimlog_drv" -args "$marker" \
    -config "$PWD/shimlog.conf"
then
	echo "FAIL: minix-service up failed"
	exit 1
fi
n=0
while ! grep -q "$marker" /var/log/messages && [ $n -lt 10 ]; do
	sleep 1
	n=$((n+1))
done
minix-service down shimlog_drv
if grep "$marker" /var/log/messages; then
	exit 0
fi
echo "FAIL: the output of the shim in a service is not in the kernel log"
exit 1
