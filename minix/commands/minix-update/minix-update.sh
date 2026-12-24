#!/bin/sh
#
# minix-update: update the system with the packages of its repository.
#
# The packages of the system have an interface number (the annotation
# minix_interface, docs/packaging.md). The C library and the servers send
# messages to each other: a new C library does not work with servers of a
# different interface.
#
# - The same interface: "pkg upgrade" on the running system. If the kernel
#   package is new, copy the kernel and the boot modules to the directory
#   that GRUB starts them from, and tell the user to restart.
# - A new interface: download the packages, and write PENDING. At the next
#   start, /etc/rc runs "minix-update -b" before the daemons. It installs the
#   packages from the cache with no network, copies the kernel, and starts the
#   computer again. After "pkg upgrade", the programs on the disk are of the
#   new interface and do not work with the servers that run: the script uses
#   copies of the earlier programs (all are static) until the restart.
#
# The kernel package installs its files in /boot/minix/.temp of the root file
# system. GRUB starts the kernel from one of these:
#
# - an installed system (minix-install): /minix of the /boot partition. The
#   partition is in /etc/fstab, and it is not mounted.
# - a disk image: /boot/minix_default of the root file system.
#
# The earlier kernel stays in the directory with the suffix .old.

prog=minix-update
TEMP=/boot/minix/.temp
PENDING=/var/db/minix-update.pending
# The programs that the script uses after "pkg upgrade".
TOOLS="cp mkdir mktemp mount umount rm grep sync reboot"
dryrun=
yes=
boot=

usage()
{
	echo "usage: $prog [-ny]" >&2
	echo "       $prog -b" >&2
	exit 2
}

die()
{
	echo "$prog: $*" >&2
	exit 1
}

# The interface number of a package: "pkg query" for the installed package,
# "pkg rquery" for the package of the repository.
interface()	# COMMAND
{
	pkg $1 '%At %Av' minix-kernel 2>/dev/null |
	    awk '$1 == "minix_interface" { print $2 }'
}

# Copy the files of the kernel package to the directory of GRUB.
install_kernel()
{
	if mount | grep -q ' on /boot '
	then
		# pkg wrote the files to the mounted partition.
		copy_kernel /boot/minix/.temp /boot/minix
	elif grep -q '^[^#]*[ 	]/boot[ 	]' /etc/fstab
	then
		# The partition hides /boot/minix/.temp of the root file system.
		tmp=$(mktemp -d /tmp/$prog.XXXXXX) || die "no temporary directory"
		cp -p $TEMP/* $tmp/ || die "cannot copy $TEMP"
		mount /boot || die "cannot mount /boot"
		copy_kernel $tmp /boot/minix
		umount /boot
		rm -rf $tmp
	elif [ -d /boot/minix_default ]
	then
		copy_kernel $TEMP /boot/minix_default
	else
		die "no directory for the kernel in /boot"
	fi
}

copy_kernel()	# FROM TO
{
	rm -rf $2.old
	cp -Rp $2 $2.old || die "cannot copy $2 to $2.old"
	for file in $1/*
	do
		cp -p $file $2/ || die "cannot copy $file to $2"
	done
	sync
	echo "The new kernel is in $2 (the earlier kernel: $2.old)."
}

# The update to a new interface, at the start of the computer.
boot_update()
{
	[ -f $PENDING ] || return 0
	echo "Installing the update to interface $(cat $PENDING) ..."
	# Remove PENDING first: an update that fails does not start again at
	# each boot.
	rm -f $PENDING
	tools=$(mktemp -d /tmp/$prog.XXXXXX) || die "no temporary directory"
	for tool in $TOOLS
	do
		cp -p "$(command -v $tool)" $tools/ || die "cannot copy $tool"
	done
	PATH=$tools:$PATH
	# The cache has the packages: no catalogue, no network.
	pkg upgrade -y -U || {
		echo "$prog: pkg upgrade failed; the system can be incomplete" >&2
		sync
		exit 1
	}
	install_kernel
	echo "The update is complete. The computer starts again."
	sync
	reboot
}

while getopts bny opt
do
	case $opt in
	b)	boot=yes ;;
	n)	dryrun=yes ;;
	y)	yes=yes ;;
	*)	usage ;;
	esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] || usage
[ "$(id -u)" -eq 0 ] || die "only root can update the system"
if [ -n "$boot" ]
then
	boot_update
	exit 0
fi

pkg update -q || die "pkg cannot get the catalogue of the repository"
local=$(interface query)
remote=$(interface rquery)
[ -n "$local" ] || die "pkg does not know the package minix-kernel"
[ -n "$remote" ] || die "the repository has no package minix-kernel"

if [ -n "$dryrun" ]
then
	[ "$remote" = "$local" ] ||
	    echo "The repository has interface $remote; the system has interface $local."
	pkg upgrade -n
	exit 0
fi

if [ "$remote" != "$local" ]
then
	echo "The repository has interface $remote; the system has interface $local."
	echo "The packages are installed at the next start of the computer."
	pkg upgrade -F ${yes:+-y} || die "pkg cannot download the packages"
	echo "$remote" >$PENDING || die "cannot write $PENDING"
	sync
	echo "Restart the computer to install the update: shutdown -r now"
	exit 0
fi

kernel=$(pkg query %v minix-kernel)
pkg upgrade ${yes:+-y} || die "pkg upgrade failed"
if [ "$(pkg query %v minix-kernel)" != "$kernel" ]
then
	install_kernel
	echo "Restart the computer for the new kernel: shutdown -r now"
fi
