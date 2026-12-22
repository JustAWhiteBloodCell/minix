#!/bin/sh
# Start the test services svc_replyflag_s and svc_replyflag_c with RS, read the result
# file of the server, and stop the services.
out="$PWD/svc_replyflag.out"
rm -f "$out"
: > "$out"
chmod 666 "$out"
for n in s c; do
	cp svc_replyflag svc_replyflag_$n
	if ! minix-service up "$PWD/svc_replyflag_$n" -args "$n $out" \
	    -config "$PWD/svc_replyflag_$n.conf"; then
		echo "FAIL: minix-service up of svc_replyflag_$n failed"
		minix-service down svc_replyflag_s 2>/dev/null
		exit 1
	fi
done
n=0
while [ ! -s "$out" ] && [ $n -lt 10 ]; do
	sleep 1
	n=$((n+1))
done
minix-service down svc_replyflag_c
minix-service down svc_replyflag_s
[ -s "$out" ] || echo "FAIL: svc_replyflag_s wrote no result"
cat "$out"
[ "$(cat "$out")" = ok ]
