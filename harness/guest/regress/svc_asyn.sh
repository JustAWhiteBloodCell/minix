#!/bin/sh
# Start the test services svc_asyn_rcv and svc_asyn_snd with RS, read their
# result files, and stop the services.
if [ ! -x svc_asyn ]; then
	cc -static -D_MINIX_SYSTEM=1 -o svc_asyn svc_asyn.c -lsys || exit 1
fi
for n in rcv snd; do
	rm -f "$PWD/svc_asyn_$n.out"
	: > "$PWD/svc_asyn_$n.out"
	chmod 666 "$PWD/svc_asyn_$n.out"
	cp svc_asyn svc_asyn_$n
done
for n in rcv snd; do
	if ! minix-service up "$PWD/svc_asyn_$n" \
	    -args "$n $PWD/svc_asyn_$n.out" -config "$PWD/svc_asyn_$n.conf"
	then
		echo "FAIL: minix-service up of svc_asyn_$n failed"
		minix-service down svc_asyn_rcv 2>/dev/null
		exit 1
	fi
done
n=0
while { [ ! -s svc_asyn_rcv.out ] || [ ! -s svc_asyn_snd.out ]; } &&
    [ $n -lt 120 ]; do
	sleep 1
	n=$((n+1))
done
minix-service down svc_asyn_snd
minix-service down svc_asyn_rcv
status=0
for n in rcv snd; do
	if [ ! -s svc_asyn_$n.out ]; then
		echo "FAIL: svc_asyn_$n wrote no result"
		status=1
	elif [ "$(cat svc_asyn_$n.out)" != ok ]; then
		cat svc_asyn_$n.out
		status=1
	fi
done
[ $status -eq 0 ] && echo ok
exit $status
