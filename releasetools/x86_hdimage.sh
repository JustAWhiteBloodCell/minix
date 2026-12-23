#!/usr/bin/env bash
set -e

#
# This script creates a bootable image and should at some point in the future
# be replaced by the proper NetBSD infrastructure.
#

: ${ARCH=i386}
: ${OBJ=../obj.${ARCH}}
: ${TOOLCHAIN_TRIPLET=i586-elf32-minix-}
: ${BUILDSH=build.sh}

: ${SETS="minix-base minix-comp minix-games minix-man minix-tests tests"}
: ${IMG=minix_x86.img}

if [ ! -f ${BUILDSH} ]
then
	echo "Please invoke me from the root source dir, where ${BUILDSH} is."
	exit 1
fi

# we create a disk image of about 2 gig's
# for alignment reasons, prefer sizes which are multiples of 4096 bytes
: ${BOOTXX_SECS=32}
: ${ROOT_SIZE=$((  192*(2**20) - ${BOOTXX_SECS} * 512 ))}
: ${HOME_SIZE=$((  128*(2**20) ))}
: ${USR_SIZE=$((  1728*(2**20) ))}

# set up disk creation environment
. releasetools/image.defaults
. releasetools/image.functions

echo "Building work directory..."
build_workdir "$SETS"

echo "Adding extra files..."
workdir_add_hdd_files

# add kernels
add_link_spec "boot/minix_latest" "minix_default" extra.kernel
workdir_add_kernel minix_default
workdir_add_kernel minix/$RELEASE_VERSION

# add boot.cfg
cat >${ROOT_DIR}/boot.cfg <<END_BOOT_CFG
menu=Start MINIX 3:load_mods /boot/minix_default/mod*; multiboot /boot/minix_default/kernel rootdevname=c0d0p0
menu=Start latest MINIX 3:load_mods /boot/minix_latest/mod*; multiboot /boot/minix_latest/kernel rootdevname=c0d0p0
menu=Start latest MINIX 3 in single user mode:load_mods /boot/minix_latest/mod*; multiboot /boot/minix_latest/kernel rootdevname=c0d0p0 bootopts=-s
menu=Start MINIX 3 ALIX:load_mods /boot/minix_default/mod*;multiboot /boot/minix_default/kernel rootdevname=c0d0p0 console=tty00 consdev=com0 ata_no_dma=1
menu=Edit menu option:edit
menu=Drop to boot prompt:prompt
clear=1
timeout=5
default=2
menu=Start MINIX 3 ($RELEASE_VERSION):load_mods /boot/minix/$RELEASE_VERSION/mod*; multiboot /boot/minix/$RELEASE_VERSION/kernel rootdevname=c0d0p0
END_BOOT_CFG
add_file_spec "boot.cfg" extra.boot

# The disk signature in the MBR of the image (8 hexadecimal digits, not 0). The
# boot option rootdisksig gives it to the boot RAM disk, which then finds the
# root file system on this disk, also if a different disk is c0d0 (for
# example the internal disk of a computer that starts from a USB stick).
DISK_SIG=00000000
while [ ${DISK_SIG} = 00000000 ]
do	DISK_SIG=$(od -An -N4 -tx4 /dev/urandom | tr -d ' ')
done

# GRUB_DIR has the modules of GRUB for BIOS (i386-pc). GRUB reads the root file
# system: its files, the kernel and the boot modules are in /boot.
if [ -n "${GRUB_DIR}" ]
then
	echo "Adding the files of GRUB..."
	BOOT_DIR=${WORK_DIR}/grub/boot
	mkdir -p ${BOOT_DIR}/minix_default
	cp -R ${GRUB_DIR} ${BOOT_DIR}/grub
	GRUB_KERNEL=/boot/minix_default/kernel
	if [ "${ARCH}" = amd64 ]
	then
		# The 32-bit multiboot stub that starts the 64-bit kernel.
		GRUB_KERNEL=/boot/minix_default/kernel32
		cp ${OBJ}/minix/kernel/kernel32 ${WORK_DIR}/grub/${GRUB_KERNEL}
	fi
	menuentry()
	{
		grub_menuentry "MINIX-CS ${ARCH}$1" ${GRUB_KERNEL} \
		    "rootdevname=c0d0p0 rootdisksig=${DISK_SIG} $2" \
		    /boot/minix_default ${MODDIR}
	}
	{
		# The menu is on the screen and on the first serial port.
		echo "serial --unit=0 --speed=115200"
		echo "terminal_input console serial"
		echo "terminal_output console serial"
		grub_header
		echo "set timeout=5"
		echo "set default=0"
		# Without no_apic=0, the kernel uses the 8259 PIC and one CPU.
		menuentry "" "acpi=1 no_apic=0"
		menuentry ", one CPU" "acpi=1 no_apic=0 no_smp=1"
		menuentry ", PIC, one CPU" ""
		menuentry ", serial console" \
		    "acpi=1 no_apic=0 console=tty00 consdev=com0"
		menuentry ", single user" "acpi=1 no_apic=0 bootopts=-s"
	} > ${BOOT_DIR}/grub/grub.cfg
	chmod -R u=rwX,go=rX ${WORK_DIR}/grub
	add_tree ${WORK_DIR}/grub
fi

echo "Bundling packages..."
bundle_packages "$BUNDLE_PACKAGES"

echo "Creating specification files..."
create_input_spec
create_protos "usr home"

# Clean image
if [ -f ${IMG} ]	# IMG might be a block device
then
	rm -f ${IMG}
fi

#
# Generate /root, /usr and /home partition images.
#
echo "Writing disk image..."

# all sizes are written in 512 byte blocks
ROOTSIZEARG="-b $((${ROOT_SIZE} / 512 / 8))"
USRSIZEARG="-b $((${USR_SIZE} / 512 / 8))"
HOMESIZEARG="-b $((${HOME_SIZE} / 512 / 8))"

ROOT_START=${BOOTXX_SECS}
echo " * ROOT"
_ROOT_SIZE=$(${CROSS_TOOLS}/nbmkfs.mfs -d ${ROOTSIZEARG} -I $((${ROOT_START}*512)) ${IMG} ${WORK_DIR}/proto.root)
_ROOT_SIZE=$(($_ROOT_SIZE / 512))
USR_START=$((${ROOT_START} + ${_ROOT_SIZE}))
echo " * USR"
_USR_SIZE=$(${CROSS_TOOLS}/nbmkfs.mfs  -d ${USRSIZEARG}  -I $((${USR_START}*512))  ${IMG} ${WORK_DIR}/proto.usr)
_USR_SIZE=$(($_USR_SIZE / 512))
HOME_START=$((${USR_START} + ${_USR_SIZE}))
echo " * HOME"
_HOME_SIZE=$(${CROSS_TOOLS}/nbmkfs.mfs -d ${HOMESIZEARG} -I $((${HOME_START}*512)) ${IMG} ${WORK_DIR}/proto.home)
_HOME_SIZE=$(($_HOME_SIZE / 512))

#
# Write the partition table using the natively compiled
# minix partition utility
#
${CROSS_TOOLS}/nbpartition -m ${IMG} ${BOOTXX_SECS} 81:${_ROOT_SIZE}* 81:${_USR_SIZE} 81:${_HOME_SIZE}

# The disk signature: a 32-bit number at byte 440 of the MBR, little-endian.
printf "\\x${DISK_SIG:6:2}\\x${DISK_SIG:4:2}\\x${DISK_SIG:2:2}\\x${DISK_SIG:0:2}" |
    dd of=${IMG} bs=1 seek=440 conv=notrunc status=none

# The boot blocks are i386 code (see workdir_add_hdd_files).
if [ ${ARCH} = i386 ]
then
	${CROSS_TOOLS}/nbinstallboot -f -m ${ARCH} ${IMG} ${DESTDIR}/usr/mdec/bootxx_minixfs3
fi

echo ""
echo "Disk image at `pwd`/${IMG}"
echo ""
echo "To boot this image on kvm using the bootloader:"
echo "qemu-system-i386 --enable-kvm -m 256 -hda `pwd`/${IMG}"
echo ""
echo "To boot this image on kvm:"
echo "cd ${MODDIR} && qemu-system-i386 --enable-kvm -m 256M -kernel kernel -append \"rootdevname=c0d0p0\" -initrd \"${mods}\" -hda `pwd`/${IMG}"
