#!/bin/sh
# Start the test service tty_fb_srv. It gives TTY a frame buffer of
# 640x480 pixels with a TTY_FB_SET request (the request of a display driver
# such as i915). Check that the console changes to 80x30 characters, that
# TTY draws the console on the frame buffer and notifies the service after
# it draws, and that TTY stops its use of the frame buffer after a request
# with the address 0. See tty_fb_srv.c.
cc -static -D_MINIX_SYSTEM=1 -o tty_fb_srv tty_fb_srv.c -lsys || exit 1
out="$PWD/tty_fb.out"
rm -f "$out"
: > "$out"
chmod 666 "$out"
fail=0
minix-service up "$PWD/tty_fb_srv" -args "$out" \
	-config "$PWD/tty_fb_srv.conf" || exit 1
i=0
while ! grep -q -e sent -e FAIL "$out" && [ $i -lt 10 ]; do
	sleep 1; i=$((i+1))
done
sleep 1
size=$(stty size < /dev/ttyv1)
if [ "$size" != "30 80" ]; then
	echo "FAIL the console is \"$size\" (lines columns), not \"30 80\""
	fail=1
fi
echo "tty_fb: text on the frame buffer" > /dev/ttyv1
sleep 1
# Write to the console while the service stops TTY and waits, until the
# service writes its result.
(i=0; while ! grep -q -e stopped -e "FAIL TTY drew" "$out" &&
    [ $i -lt 5000 ]; do
	echo "tty_fb: after the stop $i" > /dev/ttyv1; i=$((i+1))
done) &
minix-service down tty_fb_srv
wait
i=0
while ! grep -q -e stopped -e "FAIL TTY drew" "$out" && [ $i -lt 10 ]; do
	sleep 1; i=$((i+1))
done
grep FAIL "$out" && fail=1
for w in "ok cleared" "ok text" "ok notified" "ok stopped"; do
	grep -q "^$w" "$out" || { echo "FAIL no \"$w\" from the service"; fail=1; }
done
[ $fail -eq 0 ] && echo "ok: TTY draws the console on the frame buffer of TTY_FB_SET"
exit $fail
