#!/bin/sh
# Start the test service ds_publish_srv with RS. The service sends publish
# requests to DS that must fail, and writes the results to a file. The
# comment at the top of ds_publish_srv.c gives the root causes.
cc -static -D_MINIX_SYSTEM=1 -o ds_publish_srv ds_publish_srv.c -lsys || exit 1
out="$PWD/ds_publish.out"
rm -f "$out"
: > "$out"
chmod 666 "$out"
minix-service up "$PWD/ds_publish_srv" -args "$out" \
	-config "$PWD/ds_publish_srv.conf" || exit 1
i=0
while ! grep -q '^done' "$out" && [ $i -lt 10 ]; do
	sleep 1; i=$((i+1))
done
minix-service down ds_publish_srv
cat "$out"
if ! grep -q '^done' "$out"; then
	echo "FAIL the service did not complete the checks"; exit 1
fi
! grep -q FAIL "$out"
