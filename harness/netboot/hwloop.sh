#!/bin/bash
# Build MINIX-CS, start it on a real computer over the network, and test it.
#
# Usage: hwloop.sh [--no-build] [--x11] [--sets SETS] [--no-test]
#                   [--boot-opt OPT]...
#
# The steps:
#  1. mxh build --arch amd64 --smp (not with --no-build).
#  2. hwkit.sh: the test programs into the overlay.
#  3. mxh build netboot with the sets of the RAM disk and the overlay.
#  4. A web server for .mxh/netboot on the port of the URL, if the port
#     has no server. A python http.server of a different directory on
#     the port is stopped first.
#  5. The power of the computer off, 10 seconds, on.
#  6. Wait until the computer answers SSH (at most HW_WAIT seconds).
#  7. hwtest.py. The output also goes to .mxh/hwtest/DATE.log.
#
# The settings are local to the network of the user. They are not in the
# repository: the script reads them from the environment or from the file
# $HW_ENV (default ~/.config/mxh/hw.env), a shell file with these variables:
#  HW_URL        URL of the web server, http://HOST:PORT/ (HOST is the
#                address of the host on the network of the computer)
#  HW_MAC        MAC address of the network card of the computer
#  HW_POWER_OFF  command that turns the power of the computer off
#  HW_POWER_ON   command that turns the power of the computer on
#  HW_KEY        SSH key; its public half is in the overlay
#  HW_OVERLAY    overlay directory (root/.ssh/authorized_keys)
#  HW_WAIT       seconds to wait for SSH (default 600)
# --boot-opt adds a boot option to the default entry of the GRUB menu,
# for example --boot-opt ipc_fast=1.
# --x11 builds with X11 and adds the sets xbase, xetc and xserver to the
# RAM disk. The set xfont (73 MB) makes the RAM disk too large for some
# computers: only the fonts of fonts/misc go in, through a copy of the
# overlay in the state directory. Then use startx on the console.
# --sets gives the sets of the RAM disk, for example --sets minix-base
# with --x11: minix-install(8) then gets the X11 sets from the web server.
# --no-test stops when the computer answers SSH, and does not run
# hwtest.py.
set -e -o pipefail
top=$(cd "$(dirname "$0")/../.." && pwd)
mxh=$top/harness/bin/mxh
state=${MXH_STATE:-$top/.mxh}
[ -f "${HW_ENV:-$HOME/.config/mxh/hw.env}" ] && . "${HW_ENV:-$HOME/.config/mxh/hw.env}"
for v in HW_URL HW_MAC HW_POWER_OFF HW_POWER_ON HW_KEY HW_OVERLAY
do
	eval "[ -n \"\$$v\" ]" || { echo "hwloop: $v is not set" >&2; exit 2; }
done
build=1
x11=
sets=
test=1
opts=
while [ $# -gt 0 ]
do
	case $1 in
	--no-build) build=0 ;;
	--x11) x11=--x11 ;;
	--sets) sets=$2; shift ;;
	--no-test) test=0 ;;
	--boot-opt) opts="$opts $2"; shift ;;
	*) echo "usage: $0 [--no-build] [--x11] [--sets SETS] [--no-test]" \
	    "[--boot-opt OPT]..." >&2; exit 2 ;;
	esac
	shift
done
hostport=${HW_URL#http://}
hostport=${hostport%%/*}
host=${hostport%:*}
port=${hostport##*:}
net=${host%.*}

[ $build = 0 ] || "$mxh" build --arch amd64 --smp $x11
sh "$top/harness/netboot/hwkit.sh" "$HW_OVERLAY" "$state"
overlay=$HW_OVERLAY
[ -n "$sets" ] || if [ -n "$x11" ]
then	sets="minix-base xbase xetc xserver"
else	sets=minix-base
fi
case " $sets " in
*" xserver "*)
	overlay=$state/hw-overlay
	rm -rf "$overlay"
	cp -a "$HW_OVERLAY" "$overlay"
	xfont=$(find "$state/obj.amd64-smp/releasedir" -name xfont.tgz | sed -n 1p)
	tar -xzf "$xfont" -C "$overlay" ./usr/X11R7/lib/X11/fonts/misc ;;
esac
"$mxh" build netboot --arch amd64 --smp $x11 --sets "$sets" \
    --overlay "$overlay" --url "$HW_URL"
dir=$state/netboot
if [ -n "$opts" ]
then	# The first line that loads the kernel is in the default entry.
	awk -v o="$opts" '!d && /^[ \t]*\$multiboot \/kernel/ { $0 = $0 o; d = 1 }
	    { print }' \
	    "$dir/grub.cfg" > "$dir/grub.cfg.new"
	mv "$dir/grub.cfg.new" "$dir/grub.cfg"
fi

# Each command reads all of its input: with pipefail, a command that
# stops early (head -1) gives SIGPIPE to the command before it.
pid=$(ss -ltnpH "sport = :$port" | sed -n 's/.*pid=\([0-9]*\).*/\1/p' | sed -n 1p)
if [ -n "$pid" ] && [ "$(readlink /proc/$pid/cwd)" != "$dir" ]
then	if tr '\0' ' ' < /proc/$pid/cmdline | grep -q 'http.server\|httpserve.py'
	then	kill "$pid"; sleep 1; pid=
	else	echo "hwloop: port $port has a different server (pid $pid)" >&2; exit 1
	fi
fi
if [ -z "$pid" ]
then	(cd "$dir" && setsid nohup python3 "$top/harness/mxh/httpserve.py" "$port" \
	    > "$state/netboot-http.log" 2>&1 &)
	sleep 1
fi

echo "hwloop: power cycle"
sh -c "$HW_POWER_OFF" > /dev/null
sleep 10
sh -c "$HW_POWER_ON" > /dev/null
start=$(date +%s)
sleep 60
addr=
while [ $(( $(date +%s) - start )) -lt "${HW_WAIT:-600}" ]
do
	addr=$(ip neigh | awk -v m="$HW_MAC" 'tolower($0) ~ tolower(m) && $1 ~ /^[0-9.]+$/ && !f { print $1; f = 1 }')
	if [ -n "$addr" ] && timeout 3 bash -c "exec 3<>/dev/tcp/$addr/22" 2>/dev/null
	then	break
	fi
	[ -n "$addr" ] || for i in $(seq 1 254); do ping -c1 -W1 "$net.$i" > /dev/null 2>&1 & done
	wait
	addr=
	sleep 5
done
[ -n "$addr" ] || { echo "hwloop: no SSH after ${HW_WAIT:-600} s" >&2; exit 1; }
echo "hwloop: $addr answers SSH after $(( $(date +%s) - start )) s"
[ $test = 1 ] || exit 0
mkdir -p "$state/hwtest"
log=$state/hwtest/$(date +%Y%m%d-%H%M%S).log
"$top/harness/netboot/hwtest.py" "$addr" "$HW_KEY" | tee "$log"
