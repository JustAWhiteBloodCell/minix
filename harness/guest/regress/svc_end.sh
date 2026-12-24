#!/bin/sh
# A service ends while the MIB service waits for its reply to a sysctl. RS
# must then run the recovery script of the service. The comment at the top
# of svc_end_srv.c gives the root cause.
cc -static -D_MINIX_SYSTEM=1 -o svc_end_srv svc_end_srv.c -lsys || exit 1
cc -o svc_end svc_end.c || exit 1
mark="$PWD/svc_end.mark"
script="$PWD/svc_end_rs.sh"
rm -f "$mark"
cat > "$script" <<EOS
#!/bin/sh
exec > /dev/console 2>&1
export PATH=/sbin:/usr/sbin:/bin:/usr/bin
touch "$mark"
minix-service down "\$1"
EOS
chmod 755 "$script"
minix-service up "$PWD/svc_end_srv" -config "$PWD/svc_end_srv.conf" \
	-script "$script" || exit 1
./svc_end "$mark"
r=$?
rm -f "$mark" "$script"
exit $r
