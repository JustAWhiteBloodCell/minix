#!/bin/sh
#
# minix-install - install the running MINIX-CS system on a disk.
#
# The program erases one disk, makes the partitions and the file systems,
# copies the files of the running system to them, and installs GRUB for a
# BIOS and for UEFI. It needs the GRUB files and the boot modules in /usr/mdec: the USB
# image and the network boot image have them (releasetools/
# x86_usbimage_grub.sh).
#
# The layout of the disk (MBR). The disk drivers sort the partitions by
# their position, thus the order on the disk gives the names.
#
#   sectors 0-2047  the MBR and the core image of GRUB
#   s1 (p0)         /boot, ext2: the kernel, the boot modules, GRUB
#   s2 (p1)         /, UFS2
#   s3 (p2)         /home, UFS (not on a small disk)
#   the last one    the EFI system partition, FAT: GRUB for UEFI
#
# With -f zfs, s2 is the ZFS pool zroot, with the datasets zroot/ROOT (/) and
# zroot/home (/home), and there is no s3.
#
# Only /boot depends on GRUB. The boot RAM disk finds the type of the root
# file system itself (rootprobe -r), thus a root file system of a different
# type changes only the type of s2 and the program that makes it. For ZFS, the
# RAM disk imports the pool and mounts the dataset ROOT.

PATH=/sbin:/usr/sbin:/bin:/usr/bin
export PATH

GRUB=/usr/mdec/grub		# boot.img, core.img, i386-pc and esp.img
KERNEL=/usr/mdec/minix		# the kernel and the boot modules
KEYMAPS=/usr/lib/keymaps
ZONEINFO=/usr/share/zoneinfo
TARGET=/mnt			# where the new file systems are mounted
LOG=/tmp/minix-install.log
INDEX=/tmp/minix-install.sets	# the list of the sets
MEDIA=/tmp/minix-install.media	# where the USB stick is mounted
REPOS=/tmp/minix-install.repos	# the configuration of pkg for the packages
PKG_DB=/var/db/pkg/local.sqlite	# the database of pkg of a system from packages
X11_SETS="xbase xetc xfont xserver"	# the sets of the name "x11"

ZPOOL=zroot			# the pool of a root file system on ZFS
GAP_SECTORS=2048
BOOT_MB=256
ESP_MB=256			# the size of the file system in esp.img
MIN_ROOT_MB=8192		# automatic size of /, if there is a /home
MAX_ROOT_MB=32768
MAX_DISK_MB=2097151		# an MBR has sector numbers of 32 bits
GRUB_TIMEOUT=5

prog=$(basename "$0")
dryrun=
yes=
hostname=
home_mb=
root_mb=
keymap=
timezone=
sets=				# the sets to add, or "none"
sets_from=			# their directory or http:// address
packages_from=			# the directory of the packages, on a system from packages
mounted=			# the mount points, the last one first
fstype=				# the type of /: ufs or zfs
pool=				# the imported pool, until its export

usage()
{
	cat >&2 <<EOF
Usage: $prog [-ny] [-f ufs|zfs] [-H hostname] [-h home_mb] [-k keymap]
	[-r root_mb] [-s sets] [-u sets_from] [-z timezone] [disk]
EOF
	exit 1
}

cleanup()
{
	cd /
	for dir in $mounted
	do	umount "$dir" >/dev/null 2>&1
	done
	mounted=
	[ -z "$pool" ] || zpool export $pool >/dev/null 2>&1
	pool=
}

die()
{
	trap - INT TERM
	echo "$prog: $*" >&2
	cleanup
	[ -z "$erased" ] ||
	    echo "$prog: the disk $disk is not complete and does not start" >&2
	exit 1
}

# Run a command with its output in the log. Stop if it fails.
run()
{
	echo "+ $*" >>$LOG
	"$@" >>$LOG 2>&1 || {
		tail -n 10 $LOG >&2
		die "failed: $* (log: $LOG)"
	}
}

# Ask a question: ask VARIABLE PROMPT DEFAULT
ask()
{
	printf '%s [%s] ' "$2" "$3"
	read -r answer || die "no answer"
	eval "$1=\${answer:-\$3}"
}

is_number()
{
	case $1 in
	""|*[!0-9]*)	return 1 ;;
	esac
}

# --- The disks --------------------------------------------------------------

# The label of the driver with the major number $1.
driver_of_major()
{
	awk -v major="$1" '$1 == major { print $2 }' /proc/dmap
}

# The USB image and the network boot start no disk driver (boot option
# disks=no). Start the drivers of all disk controllers.
start_all_drivers()
{
	started=$(sh /etc/rc.disks 2>>$LOG)
	[ -z "$started" ] || echo "Started the disk drivers:" $started

	# devfs adds the disks when their drivers answer: a SATA controller
	# waits 5 seconds for its disks.
	wait=15
	while [ $wait -gt 0 ]
	do
		missing=
		majors=" $(lsblk -d -l -n -o MAJ:MIN | sed 's/:.*//' |
		    tr -s ' \n' '  ')"
		for label in $started
		do
			major=$(awk -v l=$label '$2 == l { print $1 }' \
			    /proc/dmap)
			case $majors in
			*" $major "*)	;;
			*)		missing=yes ;;
			esac
		done
		[ -n "$missing" ] || break
		sleep 1
		wait=$((wait - 1))
	done
}

# Write a line for each disk that the system can start from:
#	NAME MAJOR BYTES MINIX-NAME
# The boot RAM disk does not start the drivers of USB disks and vnd disks.
list_disks()
{
	lsblk -d -l -n -b -o NAME,TYPE,MAJ:MIN,SIZE,RO,MINIX |
	while read -r name type majmin size ro minix
	do
		[ "$type" = disk ] && [ "$ro" = 0 ] && [ -n "$minix" ] ||
		    continue
		is_number "$size" && [ "$size" -gt 0 ] || continue
		case $(driver_of_major ${majmin%%:*}) in
		virtio_blk_*|nvme_*|ahci_*|at_wini_*)
			echo "$name ${majmin%%:*} $size $minix" ;;
		esac
	done
}

# Set disk, disk_mb, minix_disk (its MINIX name when it starts) and
# disk_opts (the boot options that start its driver) for the disk $1.
select_disk()
{
	disk=${1#/dev/}
	set -- $(list_disks | awk -v d="$disk" '$1 == d')
	[ $# -eq 4 ] || die "$disk is not a disk that MINIX-CS can start from"
	disk_mb=$(($3 / 1048576))
	[ $disk_mb -le $MAX_DISK_MB ] || disk_mb=$MAX_DISK_MB
	label=$(driver_of_major $2)
	driver=${label%_*}
	instance=${label##*_}
	# The boot RAM disk starts one driver, as the first controller.
	minix_disk=c0d${4##*d}
	case $driver in
	virtio_blk)	disk_opts="virtio_blk=yes disk_instance=$instance" ;;
	nvme)		disk_opts="nvme=yes disk_instance=$instance" ;;
	ahci)		disk_opts="ahci=yes disk_instance=$instance" ;;
	at_wini)	disk_opts="virtio_blk=no nvme=no ahci=no"
			minix_disk=c${instance}d${4##*d} ;;
	esac
	in_use=$(lsblk -l -n -o MOUNTPOINT /dev/$disk | grep /)
	[ -z "$in_use" ] ||
	    die "$disk is in use: a file system is mounted on" $in_use
}

# --- The sets ---------------------------------------------------------------

# The RAM of some computers is too small for a system with a compiler. The
# USB image and the web server of the network boot have the directory "sets"
# with more parts of the system. Its file INDEX has a line for each set:
#	NAME KILOBYTES SHA512
#
# A USB image or a network boot from packages has the directory "packages"
# in its place: a repository of pkg(8). Its file SETS has a line for each
# set:
#	NAME KILOBYTES PACKAGE...
# The questions stay the same; pkg then adds the packages of the sets.

# Get the file $1 of the sets as the file $2.
get_set_file()
{
	case $sets_from in
	http://*|https://*)	curl -f -s -S -o "$2" "$sets_from/$1" ;;
	*)			cp "$sets_from/$1" "$2" ;;
	esac
}

# Find the sets: the option -u, the boot option packages= or sets= (network
# boot), or a USB stick with the USB image. Set sets_from, and packages_from
# for a repository of packages, or leave them empty.
find_sets()
{
	if [ -z "$sets_from" ]
	then
		sets_from=$(sysenv packages) || sets_from=$(sysenv sets) ||
		    sets_from=
	fi
	if [ -z "$sets_from" ]
	then
		run mkdir -p $MEDIA
		for device in $(lsblk -l -n -o NAME,FSTYPE |
		    awk '$2 == "iso9660" { print $1 }')
		do
			mount -r -t isofs /dev/$device $MEDIA \
			    >>$LOG 2>&1 || continue
			if [ -f $MEDIA/packages/SETS ] && [ -f $PKG_DB ]
			then
				mounted="$MEDIA $mounted"
				packages_from=$MEDIA/packages
				break
			fi
			if [ -f $MEDIA/sets/INDEX ]
			then
				mounted="$MEDIA $mounted"
				sets_from=$MEDIA/sets
				break
			fi
			umount $MEDIA >>$LOG 2>&1
		done
	fi
	if [ -n "$packages_from" ]
	then
		sets_from=$packages_from
		cp $packages_from/SETS $INDEX
		return 0
	fi
	[ -n "$sets_from" ] || return 0
	sets_from=${sets_from%/}
	# Only a system from packages can add packages: pkg must know the
	# files of the running system.
	if [ -f $PKG_DB ] && get_set_file SETS $INDEX 2>>$LOG
	then
		packages_from=$sets_from
		return 0
	fi
	get_set_file INDEX $INDEX 2>>$LOG || {
		echo "$prog: no sets at $sets_from" >&2
		sets_from=
	}
}

# The sets that this system does not have. On a system from packages, a set
# is missing if one of its packages is not installed.
missing_sets()
{
	[ -n "$sets_from" ] || return 0
	while read -r name kb rest
	do
		if [ -n "$packages_from" ]
		then
			for package in $rest
			do
				pkg info -e $package || { echo $name; break; }
			done
		else
			[ -e /etc/mtree/set.$name ] || echo $name
		fi
	done <$INDEX
}

# The sets of X11 that this system does not have.
missing_x11()
{
	for name in $X11_SETS
	do
		case " $missing" in
		*" $name "*)	echo $name ;;
		esac
	done
}

# Select the sets to add. The default is the compiler and X11. The name
# "x11" is all the sets that X11 needs.
select_sets()
{
	missing=$(missing_sets | tr '\n' ' ')
	x11=$(echo $(missing_x11))
	default=
	case " $missing" in
	*" minix-comp "*)	default=minix-comp ;;
	esac
	[ -z "$x11" ] || default="$default x11"
	default=$(echo ${default:-none})
	if [ -z "$sets" ]
	then
		sets=$default
		if [ -z "$yes$dryrun" ] && [ -n "$missing" ]
		then
			echo "More parts of the system: $missing"
			[ -z "$x11" ] || echo "x11 is X11, the graphical" \
			    "display (startx): $x11"
			ask sets "Which ones to add (or none)?" "$default"
		fi
	fi
	sets=$(echo $sets | tr ',' ' ')
	[ "$sets" != none ] || sets=
	names=$sets
	sets=
	for name in $names
	do
		if [ $name = x11 ] && [ -n "$x11" ]
		then
			sets="$sets $x11"
			continue
		fi
		sets="$sets $name"
		case " $missing" in
		*" $name "*)	;;
		*)	die "no set $name to add" \
			    "(sets: ${missing:-none}, from: ${sets_from:-nowhere})" ;;
		esac
	done
	# Each set one time, also if x11 and one of its sets are given.
	sets=$(echo $(printf '%s\n' $sets | sort -u))
}

# The size of the selected sets in MB.
sets_mb()
{
	[ -n "$sets" ] || { echo 0; return; }
	awk -v sets=" $sets " 'index(sets, " " $1 " ") { kb += $2 }
	    END { print int(kb / 1024) + 1 }' $INDEX
}

# Add the packages of the selected sets to the new system with pkg: the
# new system has a copy of the database of the running system.
add_packages()
{
	list=
	for name in $sets
	do	list="$list $(awk -v n=$name '$1 == n { $1 = $2 = ""; print }' $INDEX)"
	done
	echo "Adding the packages of the sets: $sets ..."
	run mkdir -p $REPOS
	case $packages_from in
	http://*|https://*)	url=$packages_from ;;
	*)			url=file://$packages_from ;;
	esac
	# The repository of the installation medium is not signed, as the
	# sets: the system came from the same medium.
	echo "minix: { url: \"$url\", enabled: yes, signature_type: none }" \
	    >$REPOS/minix.conf
	run pkg -r $TARGET -o REPOS_DIR=$REPOS -o PKG_CACHEDIR=$TARGET/tmp/pkg \
	    -o ASSUME_ALWAYS_YES=yes install -q $list
	run rm -rf $TARGET/tmp/pkg
}

add_sets()
{
	if [ -n "$packages_from" ]
	then
		[ -z "$sets" ] || add_packages
		return
	fi
	for name in $sets
	do
		echo "Adding the set $name ..."
		file=$TARGET/tmp/$name.tgz
		run get_set_file $name.tgz $file
		sum=$(awk -v n=$name '$1 == n { print $3 }' $INDEX)
		[ "$(cksum -a sha512 -n $file | awk '{ print $1 }')" = "$sum" ] ||
		    die "the file $name.tgz is damaged"
		cd $TARGET || die "no directory $TARGET"
		run pax -r -z -pe -f $file
		cd /
		run rm $file
	done
}

# --- The plan ---------------------------------------------------------------

# The size of the files of the system in MB: / and, if it is a different
# file system, /usr.
system_mb()
{
	for dir in $trees
	do	df -k $dir | tail -n 1
	done | awk '{ kb += $(NF - 3) } END { print int(kb / 1024) + 1 }'
}

# Set root_mb and home_mb. home_mb is 0 if /home is a directory of /.
plan()
{
	avail=$((disk_mb - GAP_SECTORS / 2048 - BOOT_MB - ESP_MB - 1))
	min_mb=$((($(system_mb) + $(sets_mb)) * 5 / 4 + 256))
	[ $avail -ge $min_mb ] || die "$disk is too small:" \
	    "it has $disk_mb MB, the system needs $((disk_mb - avail + min_mb)) MB"
	if [ -z "$root_mb" ]
	then
		if [ -n "$home_mb" ]
		then	root_mb=$((avail - home_mb))
		elif [ $avail -lt $((MIN_ROOT_MB * 2)) ]
		then	root_mb=$avail
		else
			root_mb=$((avail / 4))
			[ $root_mb -ge $MIN_ROOT_MB ] || root_mb=$MIN_ROOT_MB
			[ $root_mb -le $MAX_ROOT_MB ] || root_mb=$MAX_ROOT_MB
			[ $root_mb -ge $min_mb ] || root_mb=$min_mb
		fi
	fi
	# The datasets of a pool share its space: / takes all of it.
	[ $fstype = ufs ] || { root_mb=$avail; home_mb=0; }
	[ -n "$home_mb" ] || home_mb=$((avail - root_mb))
	[ $root_mb -ge $min_mb ] ||
	    die "/ has $root_mb MB, the system needs $min_mb MB"
	[ $((root_mb + home_mb)) -le $avail ] ||
	    die "/ and /home need more than the $avail MB of $disk"
	# A very small /home is not useful.
	[ $home_mb -ge 64 ] || home_mb=0
	# The number of the EFI system partition.
	esp=3
	[ $home_mb -eq 0 ] || esp=4
}

show_plan()
{
	echo
	echo "The disk $disk now:"
	lsblk -o NAME,SIZE,TYPE,FSTYPE,LABEL /dev/$disk
	echo
	echo "The disk $disk after the installation:"
	printf '  %-8s %8d MB  %-5s %s\n' ${disk}s1 $BOOT_MB ext2 /boot
	if [ $fstype = zfs ]
	then	printf '  %-8s %8d MB  %-5s %s\n' ${disk}s2 $root_mb zfs \
		    "/ and /home (the pool $ZPOOL)"
	else	printf '  %-8s %8d MB  %-5s %s\n' ${disk}s2 $root_mb ufs /
	fi
	[ $home_mb -eq 0 ] ||
	    printf '  %-8s %8d MB  %-5s %s\n' ${disk}s3 $home_mb ufs /home
	printf '  %-8s %8d MB  %-5s %s\n' ${disk}s$esp $ESP_MB fat \
	    "(the boot loader for UEFI)"
	echo "  Sets to add: ${sets:-none}"
	echo
}

confirm()
{
	echo "ALL DATA ON THE DISK $disk WILL BE LOST."
	printf 'Type the name of the disk (%s) to continue: ' $disk
	read -r answer && [ "$answer" = $disk ] || {
		cleanup
		echo "Nothing was changed."
		exit 1
	}
}

# --- The installation -------------------------------------------------------

# A ZFS pool has two copies of its label at the end of each device. A new
# file system does not write them, thus "zpool import" finds the old pool
# also after a new installation, and an import writes into the new file
# system. Remove the labels of the disk and of its partitions.
clear_pool_labels()
{
	[ -x /usr/sbin/zpool ] || return 0
	for dev in /dev/$disk $(for n in 1 2 3 4; do echo /dev/${disk}s$n; done)
	do	[ -b $dev ] && zpool labelclear -f $dev >/dev/null 2>&1
	done
	return 0
}

make_partitions()
{
	clear_pool_labels
	# Remove the partition tables: a GPT has a copy at the end of the disk.
	sectors=$(devsize /dev/$disk)
	run dd if=/dev/zero of=/dev/$disk bs=1048576 count=1
	run dd if=/dev/zero of=/dev/$disk bs=512 seek=$((sectors - 40)) count=40

	# Some computers start only from a disk with an active partition (*).
	set -- $GAP_SECTORS "83:$((BOOT_MB * 2048))*" a5:$((root_mb * 2048))
	[ $home_mb -eq 0 ] || set -- "$@" a5:$((home_mb * 2048))
	run partition -m /dev/$disk "$@" ef:$((ESP_MB * 2048))
	set_disk_sig

	# A lookup makes devfs add the nodes of the new partitions.
	for n in $(seq 1 $esp)
	do	run test -b /dev/${disk}s$n
	done
}

# Give the MBR a random disk signature (4 bytes at byte 440), and set disk_sig.
# The boot option rootdisksig gives it to the boot RAM disk, which then finds
# the root file system on this disk also if a different disk is c0d0.
set_disk_sig()
{
	mbr=/tmp/minix-install.mbr
	disk_sig=00000000
	while [ $disk_sig = 00000000 ]
	do
		run dd if=/dev/$disk of=$mbr bs=512 count=1
		run dd if=/dev/random of=$mbr bs=1 seek=440 count=4 conv=notrunc
		run dd if=$mbr of=/dev/$disk bs=512 count=1
		disk_sig=$(rootprobe -g /dev/$disk) ||
		    die "cannot read the disk signature of $disk"
	done
	rm -f $mbr
}

mount_target()	# TYPE PARTITION DIRECTORY
{
	run mkdir -p "$3"
	run mount -t $1 /dev/$2 "$3"
	mounted="$3 $mounted"
}

clear_start()	# PARTITION
{
	# newfs does not write the first 64 KB of a UFS2 partition. A superblock
	# of an earlier file system can stay there (MFS has its superblock at
	# byte 1024), and the boot RAM disk then finds that type. Clear the
	# first 512 KB.
	run dd if=/dev/zero of=/dev/$1 bs=65536 count=8
}

# The pool of a root file system on ZFS. While the installation runs, the
# datasets are below $TARGET (the altroot of the pool). The export at the end
# writes the pool completely, and unmounts the datasets.
make_pool()
{
	run zpool create -f -R $TARGET -O compression=lz4 -O atime=off \
	    -m none $ZPOOL /dev/${disk}s2
	pool=$ZPOOL
	run zfs create -o mountpoint=/ -o canmount=noauto $ZPOOL/ROOT
	run zfs mount $ZPOOL/ROOT
	run zfs create -o mountpoint=/home $ZPOOL/home
}

make_filesystems()
{
	run newfs_ext2fs -V 0 -v boot /dev/${disk}s1
	clear_start ${disk}s2
	if [ $fstype = zfs ]
	then	make_pool
	else
		run newfs -L root /dev/${disk}s2
		mount_target ufs ${disk}s2 $TARGET
	fi
	mount_target ext2 ${disk}s1 $TARGET/boot
	if [ $home_mb -ne 0 ]
	then
		clear_start ${disk}s3
		run newfs -L home /dev/${disk}s3
		mount_target ufs ${disk}s3 $TARGET/home
	fi
}

# The files to copy below the current directory: not the other file systems,
# not the temporary files, and not the sockets (their programs make them).
list_files()
{
	find -x . \( -path ./dev -o -path ./proc -o -path ./sys -o \
	    -path ./mnt -o -path './tmp/*' -o -path './boot/*' \) -prune -o \
	    ! -type s ! \( -path './var/run/*' -type f \) -print
}

copy_tree()	# DIRECTORY
{
	echo "Copying $1 ..."
	cd $1 || die "no directory $1"
	run mkdir -p $TARGET/$1
	total=$(($(list_files | wc -l)))	# without the spaces of wc
	# pax writes a line for each file, and a line "pax: ..." for an error.
	{
		list_files | pax -rw -d -pe -v $TARGET/$1 2>&1
		echo "pax-status $?"
	} | awk -v total=$total -v log_file=$LOG '
		/^pax-status / { status = $2; next }
		/^pax: / { print >>log_file; print; next }
		{
			percent = int(++n * 100 / total)
			if (percent > 100) percent = 100
			if (percent != shown) {
				printf "\r%3d%%", percent
				fflush()
				shown = percent
			}
		}
		END { print ""; exit (status != 0) }' ||
	    die "the copy of $1 failed (log: $LOG)"
	cd /
}

configure()
{
	run mkdir -p $TARGET/dev $TARGET/proc $TARGET/sys $TARGET/mnt \
	    $TARGET/tmp $TARGET/var/run
	run chmod 1777 $TARGET/tmp
	# devfs hides these nodes. The boot uses them before it mounts devfs.
	(cd $TARGET/dev && MAKEDEV -s all) >>$LOG 2>&1 ||
	    die "cannot make the nodes in $TARGET/dev"

	# The files of the system in RAM, and the random seed of this boot.
	# The new computer makes its own host ID, and knows no pool of this one.
	run rm -f $TARGET/etc/issue $TARGET/etc/rc.ramdisk $TARGET/README.TXT \
	    $TARGET/usr/adm/tcpisn.dat $TARGET/etc/hostid \
	    $TARGET/etc/zfs/zpool.cache
	run dd if=/dev/random of=$TARGET/usr/adm/random.dat bs=1024 count=1
	# The logs start empty. The files stay: syslogd does not make them.
	for file in $(find $TARGET/usr/log $TARGET/var/log -type f)
	do	: >"$file" || die "cannot write $file"
	done

	{
		# fsck -p at the start of the system also checks /boot (pass
		# 2): after a power cut while /boot was mounted, the ext2 server
		# does not mount it until fsck marks it clean.
		echo "/dev/${disk}s1	/boot	ext2	rw,noauto	0	2"
		[ $home_mb -eq 0 ] ||
		    echo "/dev/${disk}s3	/home	ufs	rw		0	2"
		grep '^none[ 	]' /etc/fstab
	} >$TARGET/etc/fstab || die "cannot write $TARGET/etc/fstab"

	[ -z "$hostname" ] || echo "$hostname" >$TARGET/etc/hostname.file ||
	    die "cannot write $TARGET/etc/hostname.file"
	[ -z "$timezone" ] ||
	    echo "export TZ=$timezone" >$TARGET/etc/rc.timezone ||
	    die "cannot write $TARGET/etc/rc.timezone"
	[ -z "$keymap" ] || run cp $KEYMAPS/$keymap.map $TARGET/etc/keymap
}

menuentry()	# TITLE OPTIONS
{
	echo "menuentry \"$1\" {"
	echo "	\$multiboot /minix/kernel rootdevname=${minix_disk}p1 rootdisksig=$disk_sig $disk_opts $2"
	for module in $KERNEL/mod*
	do
		module=$(basename $module)
		echo "	\$module /minix/$module $module"
	done
	echo "}"
}

# GRUB reads /boot as its root. The first entry uses the options that
# started this system, because they work on this computer.
grub_cfg()
{
	opts=
	for name in acpi no_apic no_smp console consdev
	do
		value=$(sysenv $name) && opts="$opts $name=$value"
	done
	if sysenv console >/dev/null
	then
		echo "serial --unit=0 --speed=115200"
		echo "terminal_input console serial"
		echo "terminal_output console serial"
	fi
	# Multiboot does not give the kernel the data of a UEFI firmware.
	cat <<'EOF'
if [ "$grub_platform" = efi ]; then
	insmod efi_gop
	set multiboot=multiboot2
	set module=module2
else
	set multiboot=multiboot
	set module=module
fi
EOF
	echo "set timeout=$GRUB_TIMEOUT"
	echo "set default=0"
	menuentry "MINIX-CS" "${opts# }"
	menuentry "MINIX-CS, one CPU" "acpi=1 no_apic=0 no_smp=1"
	menuentry "MINIX-CS, PIC, one CPU" ""
	menuentry "MINIX-CS, serial console" \
	    "acpi=1 no_apic=0 console=tty00 consdev=com0"
	menuentry "MINIX-CS, single user" "${opts# } bootopts=-s"
}

install_boot()
{
	echo "Installing the boot loader ..."
	run mkdir -p $TARGET/boot/minix $TARGET/boot/grub
	run cp $KERNEL/kernel $KERNEL/mod* $TARGET/boot/minix/
	run cp -R $GRUB/i386-pc $TARGET/boot/grub/
	grub_cfg >$TARGET/boot/grub/grub.cfg ||
	    die "cannot write $TARGET/boot/grub/grub.cfg"
	for file in $KERNEL/*
	do	run cmp $file $TARGET/boot/minix/$(basename $file)
	done
}

# Write GRUB last: a disk that is not complete does not start.
install_grub()
{
	# Only the kernel of amd64 starts from UEFI.
	[ ! -e $GRUB/esp.img ] ||
	    run dd if=$GRUB/esp.img of=/dev/${disk}s$esp bs=1048576
	# The first 440 bytes of the MBR are code. The disk signature and the
	# partition table follow.
	run dd if=$GRUB/boot.img of=/dev/$disk bs=440 count=1
	run dd if=$GRUB/core.img of=/dev/$disk bs=512 seek=1
	run sync
	# The file systems do not empty the write cache of the disk.
	run diskctl /dev/$disk flush
}

while getopts f:H:h:k:nr:s:u:yz: opt
do
	case $opt in
	f)	fstype=$OPTARG ;;
	H)	hostname=$OPTARG ;;
	h)	home_mb=$OPTARG ;;
	k)	keymap=$OPTARG ;;
	n)	dryrun=yes ;;
	r)	root_mb=$OPTARG ;;
	s)	sets=$OPTARG ;;
	u)	sets_from=$OPTARG ;;
	y)	yes=yes ;;
	z)	timezone=$OPTARG ;;
	*)	usage ;;
	esac
done
shift $((OPTIND - 1))
[ $# -le 1 ] || usage
[ -z "$yes" ] || [ $# -eq 1 ] || die "-y needs the name of the disk"

erased=
[ "$(id -u)" = 0 ] || die "only root can install the system"
[ -z "$home_mb" ] || is_number "$home_mb" || die "bad size of /home: $home_mb"
[ -z "$root_mb" ] || is_number "$root_mb" || die "bad size of /: $root_mb"
check_fstype()
{
	case $fstype in
	ufs)	;;
	zfs)	[ -z "$home_mb$root_mb" ] ||
		    die "-h and -r are for UFS: the datasets of a pool share" \
		    "its space"
		[ -x /usr/sbin/zpool ] || die "this system has no ZFS"
		! zpool list -H -o name 2>/dev/null | grep -qx $ZPOOL ||
		    die "this system has a pool $ZPOOL: export it first" ;;
	*)	die "bad type of /: $fstype (ufs or zfs)" ;;
	esac
}
[ -z "$fstype" ] || check_fstype
for file in $GRUB/boot.img $GRUB/core.img $GRUB/i386-pc $KERNEL/kernel
do
	[ -e $file ] || die "no $file: start the USB image or the network" \
	    "boot image, and install from it"
done
trees=/
mount | grep ' on /usr ' >/dev/null && trees="/ /usr"
: >$LOG || exit 1

start_all_drivers
if [ $# -eq 0 ]
then
	[ -n "$(list_disks)" ] || die "no disk that MINIX-CS can start from"
	echo "The disks of this computer:"
	echo
	lsblk -o NAME,SIZE,TYPE,FSTYPE,LABEL $(list_disks |
	    while read -r name rest; do echo /dev/$name; done)
	echo
	first=$(list_disks | sed -n '1s/ .*//p')
	ask answer "Install MINIX-CS on which disk?" "$first"
	set -- "$answer"
fi
select_disk "$1"
find_sets
select_sets
if [ -z "$fstype" ]
then
	fstype=ufs
	[ -n "$yes" ] || [ ! -x /usr/sbin/zpool ] ||
	    ask fstype "File system of / and /home (ufs or zfs)?" ufs
	check_fstype
fi
plan
show_plan
[ -z "$dryrun" ] || { cleanup; exit 0; }
if [ -z "$yes" ]
then
	confirm
	[ -n "$hostname" ] || ask hostname "Host name?" "$(hostname)"
	[ -n "$timezone" ] || ask timezone \
	    "Time zone (a name below $ZONEINFO)?" UTC
	[ -n "$keymap" ] || ask keymap \
	    "Keyboard (a name below $KEYMAPS)?" us-std
fi
case $hostname in
*[!A-Za-z0-9.-]*)	die "bad host name: $hostname" ;;
esac
[ -z "$timezone" ] || [ -f "$ZONEINFO/$timezone" ] ||
    die "no time zone $timezone"
[ -z "$keymap" ] || [ -f "$KEYMAPS/$keymap.map" ] ||
    die "no keyboard map $keymap"

trap 'die "stopped"' INT TERM
erased=yes
echo "Making the partitions and the file systems ..."
make_partitions
make_filesystems
for tree in $trees
do	copy_tree $tree
done
add_sets
configure
install_boot
if [ -z "$yes" ]
then
	echo
	echo "The password of root on the new system:"
	chroot $TARGET passwd root ||
	    echo "The password of root is the same as on this system."
fi
run cp $LOG $TARGET/var/log/minix-install.log
for dir in $mounted
do	run umount $dir
done
mounted=
[ -z "$pool" ] || run zpool export $pool
pool=
install_grub
trap - INT TERM

echo
echo "MINIX-CS is on the disk $disk. Remove the USB stick, then type:"
echo "	shutdown -r now"
