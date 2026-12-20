#!/bin/sh
# Check the configuration of the i915 service (/etc/system.conf.d/i915)
# for each privilege that i915 uses on a real Intel GPU. The check of
# i915 in QEMU (i915_drv) has no Intel GPU, thus it does not use them.
#
# Root causes on a NUC (Iris Pro 580), one at a time:
# - no host bridge (pci class 6/0): "bridge device not found";
# - no IOPENABLE: a general protection fault at inb() of the VGA MSR;
# - no IRQCTL: "SYSTEM: denied request 19" when i915 sets up its
#   interrupt;
# - no ISA bridge (pci class 6/1): i915 found no PCH, and read a NULL
#   table of hot plug pins (lpt_digital_port_connected()).
conf=/etc/system.conf.d/i915
r=0
if [ ! -f $conf ]; then
	echo "FAIL: $conf is not there"
	exit 1
fi
# The configuration without comments, as one line.
text=$(sed 's/#.*//; s/;/ /g' $conf | tr -s ' \t\n' '   ')
for call in VIRCOPY UMAP VUMAP IRQCTL IOPENABLE; do
	case " $text " in
	*" $call "*) ;;
	*) echo "FAIL: $conf does not give the kernel call $call"; r=1 ;;
	esac
done
for class in 3/0 3/80 6/0 6/1; do
	case " $text " in
	*" $class "*) ;;
	*) echo "FAIL: $conf does not give the PCI class $class"; r=1 ;;
	esac
done
for item in "ipc " " pci " "vm MEMOBJ"; do
	case " $text " in
	*"$item"*) ;;
	*) echo "FAIL: $conf does not give \"$item\""; r=1 ;;
	esac
done
[ $r = 0 ] && echo "ok: the configuration of i915"
exit $r
