#!/bin/sh
# Check that the nvme driver gets the interrupts of an NVM Express
# controller of a real computer. The check starts the driver for each
# controller, as minix-install does, and reads 4 MB from the start of each
# disk. It does not write to a disk.
#
# Root cause of an issue: the driver used the INTx line of the controller.
# On the test NUC no interrupt came on that line (IRQ 19): the first read
# waited for ever, and devfs and VFS waited for the driver, thus the
# system stopped when minix-install started the disk drivers. The driver
# uses an MSI, and a watchdog finds completions without an interrupt and
# writes "completions without an interrupt" to the log.
#
# Each read of 64 KB must take less than the watchdog period (1 s): 4 MB
# in at most 4 s.

LOG=/var/log/messages
fail=0
count=$(grep -c ' 1/8/2/' /proc/pci)
if [ "$count" -eq 0 ]
then	echo "no NVM Express controller: nothing to check"
	exit 0
fi
i=0
major=3
while [ $i -lt "$count" ]
do
	if ! grep " nvme_$i " /proc/dmap >/dev/null
	then	minix-service -c up /service/nvme -major $major -label nvme_$i \
		    -args instance=$i || { echo "FAIL: nvme_$i does not start"; fail=1; }
	fi
	i=$((i + 1))
	major=$((major + 7))		# 3 and 10, as minix-install
done
sleep 2
for disk in $(lsblk -d -l -n -o NAME,TYPE | awk '$1 ~ /^nda/ && $2 == "disk" { print $1 }')
do
	start=$(date +%s)
	dd if=/dev/$disk of=/dev/null bs=64k count=64 2>/dev/null ||
	    { echo "FAIL: read of $disk"; fail=1; }
	secs=$(($(date +%s) - start))
	if [ $secs -gt 4 ]
	then	echo "FAIL: 4 MB of $disk in $secs s (at most 4 s)"; fail=1
	else	echo "ok: 4 MB of $disk in $secs s"
	fi
done
if grep 'nvme.*without an interrupt' $LOG
then	echo "FAIL: the nvme driver lost interrupts"; fail=1
fi
grep 'nvme: controller' $LOG | tail -n "$count"
exit $fail
