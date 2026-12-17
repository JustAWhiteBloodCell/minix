#!/bin/sh
# Check the PCI functions in the device tree of devman (/sys/devices/pci0).
#
# The PCI server adds a node for each PCI function, with the PnP
# information (vendor, device, subvendor, subdevice, class, location), and
# gives devman the driver that reserved the function. The script checks the
# nodes, and that the "driver" file of each function that a driver uses
# gives the label of the driver. Then it restarts the driver of the last
# e1000 function, and checks the DETACH and ATTACH events in /dev/devctl.
# devmand reads /dev/devctl: the script stops devmand, and starts it again
# at the end, as /etc/rc.minix does.
fail=0
tree=/sys/devices/pci0
if [ ! -d $tree ]; then
	echo "FAIL $tree is not there"
	exit 1
fi

count=0
nic=
for d in $tree/pci0:*; do
	count=$((count + 1))
	for f in vendor device subvendor subdevice class location; do
		test -s $d/$f ||
		    { echo "FAIL $d/$f is not there or empty"; fail=1; }
	done
	echo "$(basename $d) $(cat $d/vendor) $(cat $d/device)" \
	    "$(cat $d/class) driver=$(cat $d/driver)"
	case "$(cat $d/driver)" in
	e1000*) nic=$d ;;
	esac
done
if [ $count -lt 3 ]; then
	echo "FAIL $count PCI functions in the tree (at least 3)"
	fail=1
fi
test "$(cat $tree/pci0:0:0:0/vendor 2>/dev/null)" = 0x8086 ||
    { echo "FAIL the vendor of the host bridge is not 0x8086"; fail=1; }
if [ -z "$nic" ]; then
	echo "FAIL no function has the e1000 driver"
	exit 1
fi
label=$(cat $nic/driver)
test -e /proc/service/"$label" ||
    { echo "FAIL the driver $label does not run"; fail=1; }

pid=$(ps ax | awk '$5 == "devmand" || $NF == "devmand" { print $1; exit }')
if [ -n "$pid" ]; then
	kill -INT $pid
	i=0
	while kill -0 $pid 2>/dev/null && [ $i -lt 10 ]; do
		sleep 1; i=$((i+1))
	done
fi
rm -f pci_tree.events
cat /dev/devctl > pci_tree.events &
reader=$!
sleep 1
minix-service refresh "$label"
i=0
while ! grep -q "^ATTACH" pci_tree.events && [ $i -lt 10 ]; do
	sleep 1; i=$((i+1))
done
kill $reader
cat pci_tree.events
path="./devices/pci0/$(basename $nic)/"
grep -q "^DETACH $path 0x[0-9a-f]* $label\$" pci_tree.events ||
    { echo "FAIL no DETACH event for $label"; fail=1; }
grep -q "^ATTACH $path 0x[0-9a-f]* $label\$" pci_tree.events ||
    { echo "FAIL no ATTACH event for $label"; fail=1; }
test "$(cat $nic/driver)" = "$label" ||
    { echo "FAIL the driver of $nic is not $label after the restart"
      fail=1; }

rm -f /var/run/devmand.pid
devmand -d /etc/devmand -d /usr/pkg/etc/devmand
test $fail = 0 && echo ok
exit $fail
