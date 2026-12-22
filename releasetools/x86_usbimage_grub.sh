#!/usr/bin/env bash
set -e

#
# Make the files of a USB image that GRUB boots: the kernel, the boot
# modules, and a GRUB configuration. The root file system is in the RAM
# disk of the memory driver (boot option bootramdisk=1), thus the system
# does not need a driver for the USB stick. The boot option disks=no starts
# no disk driver: the system does not use the disks of the computer.
#
# harness/mxh (mxh usbimage) runs this script in the build container, after
# a build. Then grub-mkrescue makes the image from ${USB_DIR}.
#

: ${ARCH=i386}
: ${OBJ=../obj.${ARCH}}
: ${TOOLCHAIN_TRIPLET=i586-elf32-minix-}
: ${BUILDSH=build.sh}

: ${SETS="minix-base minix-comp"}
: ${CREATE_IMAGE_ONLY=1}

if [ ! -f ${BUILDSH} ]
then
	echo "Please invoke me from the root source dir, where ${BUILDSH} is."
	exit 1
fi

# set up disk creation environment
. releasetools/image.defaults
. releasetools/image.functions

: ${USB_DIR=${OBJ}/usb}

# The kernel that the boot loader starts: on amd64, the 32-bit multiboot
# stub that starts the 64-bit kernel.
if [ "${ARCH}" = amd64 ]
then	BOOT_KERNEL=${OBJ}/minix/kernel/kernel32
else	BOOT_KERNEL=${MODDIR}/kernel
fi

echo "Building work directory..."
# A new work directory: the files and the specification files of an earlier
# image (other sets, an overlay) do not go into this image.
rm -rf ${WORK_DIR}
build_workdir "$SETS"

echo "Adding extra files..."
workdir_add_ramdisk_files

# Add the files of the directory $1 to the root file system, with their
# modes and the owner root. A directory that the root file system already
# has keeps its mode.
add_tree()
{
	(cd "$1" && find . -mindepth 1 -type d) | sort | while read d
	do
		if [ ! -d "${ROOT_DIR}/${d}" ]
		then
			mkdir -p "${ROOT_DIR}/${d}"
			echo "${d} type=dir uid=0 gid=0 mode=$(stat -c %a "$1/${d}")" \
			    >> ${WORK_DIR}/extra.trees
		fi
	done
	(cd "$1" && find . -type f) | sort | while read f
	do
		cp "$1/${f}" "${ROOT_DIR}/${f}"
		echo "${f} type=file uid=0 gid=0 mode=$(stat -c %a "$1/${f}") size=$(wc -c < "${ROOT_DIR}/${f}")" \
		    >> ${WORK_DIR}/extra.trees
	done
}

# The files that minix-install(8) puts on a disk: GRUB (from GRUB_DIR), the
# kernel, and the boot modules with the boot RAM disk of a system on a disk.
if [ -n "${GRUB_DIR}" ]
then
	echo "Adding the files of the installer..."
	INSTALL_DIR=${WORK_DIR}/install
	mkdir -p ${INSTALL_DIR}/etc ${INSTALL_DIR}/usr/mdec/minix
	cp -R ${GRUB_DIR} ${INSTALL_DIR}/usr/mdec/grub
	cp ${BOOT_KERNEL} ${INSTALL_DIR}/usr/mdec/minix/kernel
	cp ${MODDIR}/mod* ${INSTALL_DIR}/usr/mdec/minix/
	cat > ${INSTALL_DIR}/etc/issue <<END_ISSUE

This MINIX-CS system is in RAM: changes are lost at shutdown.
Log in as root. To install the system on a disk, type: minix-install

END_ISSUE
	chmod -R u=rwX,go=rX ${INSTALL_DIR}
	add_tree ${INSTALL_DIR}
fi

# USB_OVERLAY is a directory whose files go into the root file system.
if [ -n "${USB_OVERLAY}" ]
then
	echo "Adding the overlay ${USB_OVERLAY}..."
	add_tree "${USB_OVERLAY}"
fi

echo "Creating specification files..."
create_input_spec
create_protos

echo "Writing ramdisk image..."
cp ${MODDIR}/mod* ${WORK_DIR}
create_ramdisk_image ${RAMDISK_SIZE}

echo "Writing the boot files..."
rm -rf ${USB_DIR}
mkdir -p ${USB_DIR}/boot/minix ${USB_DIR}/boot/grub
cp ${BOOT_KERNEL} ${USB_DIR}/boot/minix/kernel
cp ${WORK_DIR}/mod* ${USB_DIR}/boot/minix/

menuentry()
{
	echo "menuentry \"$1\" {"
	echo "	multiboot /boot/minix/kernel bootramdisk=1 disks=no $2"
	for m in ${USB_DIR}/boot/minix/mod*
	do
		echo "	module /boot/minix/$(basename $m) $(basename $m)"
	done
	echo "}"
}

{
	echo "set timeout=10"
	echo "set default=0"
	# Without no_apic=0, the kernel uses the 8259 PIC and one CPU.
	menuentry "MINIX-CS ${ARCH} (root in RAM)" "acpi=1 no_apic=0"
	menuentry "MINIX-CS ${ARCH} (root in RAM, one CPU)" \
	    "acpi=1 no_apic=0 no_smp=1"
	menuentry "MINIX-CS ${ARCH} (root in RAM, PIC, one CPU)" ""
	menuentry "MINIX-CS ${ARCH} (root in RAM, serial console)" \
	    "acpi=1 no_apic=0 console=tty00 consdev=com0"
} > ${USB_DIR}/boot/grub/grub.cfg

echo ""
echo "Boot files in ${USB_DIR}"
