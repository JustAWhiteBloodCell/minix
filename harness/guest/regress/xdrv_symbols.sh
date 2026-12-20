#!/bin/sh
#
# Each undefined symbol of an Xorg video driver module must be defined by
# Xorg, by a library of Xorg or of the module, or by a server module that
# a driver can load (for example fb, shadow or vgahw).
#
# The MINIX build of the intel driver did not compile SNA, because MINIX
# had no threads, but it defined USE_SNA and DEFAULT_ACCEL_METHOD=SNA.
# The module then called sna_init_scrn(), which no module defines, and
# Xorg stopped at that call on a NUC with i915 ("Undefined PLT symbol
# sna_init_scrn"). The linker does not find such a symbol, because a
# module may use the symbols of Xorg and of other modules.
#
# A driver module that needs libpthread also needs an Xorg that is linked
# with libpthread. libc initializes libpthread only when the program has
# it at start. A libpthread that comes with dlopen() of the module stays
# in its stub mode, and Xorg with the intel driver stopped in an endless
# sched_yield() (see dlpthread_yield.c).
#
# The check writes a FAIL line for each missing symbol or library.
# Without the X11 sets it writes "skip".

X=/usr/X11R7
DRIVERS="intel"

if [ ! -x $X/bin/Xorg ]; then
	echo "skip: no X11 sets"
	exit 0
fi

tmp=/tmp/xdrv_symbols.$$
trap 'rm -rf $tmp' EXIT
mkdir -p $tmp

# The path of a library of a NEEDED entry.
libpath() {
	for d in $X/lib /usr/lib /lib; do
		if [ -f $d/$1 ]; then
			echo $d/$1
			return
		fi
	done
}

needed() {
	readelf -d "$1" | sed -n 's/.*Shared library: \[\(.*\)\]/\1/p'
}

defined() {
	nm -D --defined-only "$1" 2>/dev/null | awk 'NF == 3 { print $3 }'
}

# The symbols of Xorg, its libraries and all server modules.
{
	defined $X/bin/Xorg
	for l in $(needed $X/bin/Xorg); do
		p=$(libpath $l)
		[ -n "$p" ] && defined $p
	done
	find $X/lib/modules -name '*.so' | while read -r m; do
		defined $m
	done
} | sort -u > $tmp/server

failures=0
for drv in $DRIVERS; do
	mod=$X/lib/modules/drivers/${drv}_drv.so
	if [ ! -f $mod ]; then
		echo "FAIL: no module $mod"
		failures=$((failures + 1))
		continue
	fi
	if needed $mod | grep -q '^libpthread\.' &&
	    ! needed $X/bin/Xorg | grep -q '^libpthread\.'; then
		echo "FAIL: $drv needs libpthread, but Xorg does not have it"
		failures=$((failures + 1))
	fi
	{
		cat $tmp/server
		for l in $(needed $mod); do
			p=$(libpath $l)
			if [ -z "$p" ]; then
				echo "FAIL: $drv: no library $l" >&2
				continue
			fi
			defined $p
		done
	} | sort -u > $tmp/defs
	# Weak symbols (w, v) can stay undefined.
	nm -D --undefined-only $mod | awk '$1 == "U" { print $2 }' |
	    sort -u > $tmp/undef
	comm -23 $tmp/undef $tmp/defs > $tmp/missing
	while read -r sym; do
		echo "FAIL: $drv: $sym is not defined"
		failures=$((failures + 1))
	done < $tmp/missing
done
[ $failures -eq 0 ] && echo "ok: the symbols of $DRIVERS are defined"
[ $failures -eq 0 ]
