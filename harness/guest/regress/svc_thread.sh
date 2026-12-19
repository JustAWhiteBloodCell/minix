#!/bin/sh
# Start the test service svc_thread_srv with RS, read its result file, and
# stop the service. The service makes POSIX threads and checks the
# privileges of each thread. The script starts and stops the service
# CYCLES times: the kernel must release the privilege structure of each
# thread, or the table of privilege structures becomes full. SCHED
# schedules the service in the odd cycles, and the kernel in the even
# cycles (svc_thread_kern.conf).
# The table has 64 entries, and approximately 45 are in use: 2 cycles of 16
# threads use more entries than are free.
CYCLES=${1:-2}
if [ ! -x svc_thread_srv ]; then
	cc -static -D_MINIX_SYSTEM=1 -o svc_thread_srv svc_thread_srv.c \
	    -lsys -lpthread || exit 1
fi
out="$PWD/svc_thread.out"
sed 's/^{$/{\
	scheduler KERNEL;/' svc_thread_srv.conf > svc_thread_kern.conf
status=0
i=0
while [ $i -lt $CYCLES ]; do
	i=$((i+1))
	conf=svc_thread_srv.conf
	[ $((i % 2)) -eq 0 ] && conf=svc_thread_kern.conf
	# The service runs as the user "service": it can write the file,
	# but it cannot make it.
	rm -f "$out"
	: > "$out"
	chmod 666 "$out"
	if ! minix-service up "$PWD/svc_thread_srv" -args "$out" \
	    -config "$PWD/$conf"; then
		echo "FAIL cycle $i: minix-service up failed"
		exit 1
	fi
	n=0
	while [ ! -s "$out" ] && [ $n -lt 10 ]; do sleep 1; n=$((n+1)); done
	minix-service down svc_thread_srv
	if [ ! -s "$out" ]; then
		echo "FAIL cycle $i: the service wrote no result"
		exit 1
	fi
	if [ "$(cat "$out")" != ok ]; then
		echo "cycle $i ($conf):"
		cat "$out"
		exit 1
	fi
done
echo "ok: $CYCLES cycles"
