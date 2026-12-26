# devfs: the device file system on /dev

This document gives the design of `devfs`, the file system that MINIX-CS
mounts on `/dev` at boot time (`/etc/rc.minix`, before the check of the
file systems). `devfs` shows a device node only for a device that a
driver serves. The names of the nodes are the FreeBSD names.

## The problem

Without devfs, `/dev` is a directory of the root file system. `MAKEDEV`
makes approximately 550 nodes at installation time. Most of these nodes
are for devices that the computer does not have (for example
`c1d7p3s3` and `eepromb3s57`). The names are MINIX names: `c0d0p1` is
controller 0, disk 0, partition 1. A node does not tell if a driver
serves it.

## The design

### The file system

`devfs` (`minix/fs/devfs`) is a vtreefs server, as `ptyfs` and `devman`
are. devfs always has these nodes:

* the directories `pts` (the mount point of `ptyfs`) and `shm` (`shmfs`);
* the nodes that VFS serves: `tty` (the controlling terminal) and `fd/0`
  to `fd/2`. A lookup of `fd/N` adds the node of descriptor N;
* the links `stdin`, `stdout` and `stderr` to `fd/0`, `fd/1` and `fd/2`.

All other nodes come from the drivers. `chmod`, `chown`, `mknod`,
`ln -s` and `rm` on devfs nodes are permitted. devfs keeps the changes in
memory until the node goes away, as FreeBSD devfs does.

### The nodes of a driver

VFS publishes the DS key `vfs.dmap` each time its device map changes (a
driver starts or stops). devfs subscribes to this key, reads the device
map (`SI_DMAP_TAB`), and compares it with the map that it read before:

* When a major gets a driver, devfs adds the nodes of the major.
* When the driver of a major stops, devfs removes the nodes of the major.
* A driver that restarts keeps its label, and its nodes stay.

The nodes of a major come from two sources:

1. **The rules** (`minix/fs/devfs/rules.c`). A rule gives one node of a
   major: the minor, the type, the mode, the owner, the group and the
   name. The rules give the nodes of the drivers that have a fixed set of
   devices. They replace `MAKEDEV`.

2. **The disks.** When a disk driver starts (the label `virtio_blk_N`,
   `ahci_N`, `at_wini_N`, `nvme_N`, `mmc_N` or `vndN`), devfs opens each
   drive of the driver with libbdev. The open of a drive reads its
   partition table. devfs then gets the size of each partition
   (`DIOCGETP`), and adds a node for each drive and for each partition
   that has a size that is not zero. The unit of a disk is the instance of
   the driver (N) times the drives of the driver, plus the drive: a disk
   keeps its name when other drivers start or stop.

   A partition table can change while the driver runs (`partition(8)`).
   A lookup of a name that is not in `/dev`, but starts with the name of
   a disk (`vnd0s2`), makes devfs probe that disk again. A probe adds
   nodes; it does not remove the nodes of partitions that went away.

   For each disk and partition on a MINIX controller major (`CTRLR()`),
   devfs also adds a link with the MINIX name in the directory `minix`:
   `/dev/minix/c0d0p1` points to `../vtbd0s2`. This name does not depend
   on the driver. The file system table of the disk images uses it
   (`/dev/minix/c0d0p1  /usr`), so that one image starts with a virtio,
   AHCI or NVMe disk.

3. **The device lists** (`minix/fs/devfs/list.c`). A driver that makes its
   devices at run time publishes the list of its devices as the DS memory
   key `devfs.LABEL`. The FreeBSD driver shim (libfbsdkpi) does this for
   the devices of `make_dev(9)` and the aliases of `make_dev_alias(9)`,
   each time the list changes. A line of the list is
   `c MINOR MODE UID GID NAME` for a device (MODE in octal), or
   `a NAME DEVICE` for an alias. devfs adds a device as a node of the
   major of the driver, and an alias as a link to the device, as FreeBSD
   does. When the list changes, devfs replaces the nodes of the list.
   The DRM core makes the devices `drm/0` to `drm/255` with mode 0660 and
   the group `video` (44), and an alias `dri/card0` (and
   `dri/renderD128` if the driver has render nodes) for each GPU that
   attaches.

### Names

| Device | FreeBSD name | MINIX name |
|---|---|---|
| virtio disk, slice 1, BSD partition a | `vtbd0`, `vtbd0s1`, `vtbd0s1a` | `c0d0`, `c0d0p0`, `c0d0p0s0` |
| SATA disk (`ahci`, `at_wini`) | `ada0`, `ada0s1` | `c0d0`, `c0d0p0` |
| NVMe disk | `nda0`, `nda0s1` | `c0d0`, `c0d0p0` |
| RAM disk | `md0` | `ram` |
| virtual terminal | `ttyv0` to `ttyv3` | `console`, `ttyc1` to `ttyc3` |
| serial port | `ttyu0` to `ttyu3` | `tty00` to `tty03` |
| keyboard, mouse | `kbd0`, `kbdmux0`, `psm0`, `sysmouse` | `kbd`, `kbdmux`, `mouse`, `mousemux` |
| sound (NetBSD `audio(4)`) | `sound0`, `audio0`, `mixer0`, `audioctl0` | `sound0`, `audio0`, `mixer0`, `audioctl0` |
| graphics | `drm/0` to `drm/255`; the links `dri/card0`, `dri/renderD128` | `dri/card0`, `dri/renderD128` |
| kernel log | `klog` | `klog` |

The slices of a disk are the four MBR partitions (`s1` to `s4`). The
MINIX sub-partitions in a slice are the BSD partitions `a` to `d`. A disk
with a GUID partition table has the partitions `p1` to `p20` (`vtbd0p1`),
as on FreeBSD: the driver gives the partitions 1 to 4 the devices of the
slices, and the partitions 5 to 20 the devices of the sub-partitions.

devfs does not have the MINIX names, other than the links in
`/dev/minix`. Programs and scripts use the FreeBSD names. devfs does not
have the old-style BSD pseudo terminals (`ttyp0`, `ptyp0`) either, as
FreeBSD: `openpty(3)` uses `/dev/ptmx` and `/dev/pts`. The pty driver
still serves them; `mknod` makes their nodes (the posix tests do this).

### Services and majors

`minix-service up ... -dev /dev/NAME` reads the major from the node. A
node of devfs exists only when its driver runs. Thus the boot scripts,
`/etc/rs.lwip` (the restart of lwip) and `vndconfig(8)` start drivers with
`-major N` (the majors of `<minix/dmap.h>`). For a file system that is
also a driver, the mount option `rsmajor=N` gives the major (devman:
`rsmajor=137` in `/etc/fstab`).

A file system mounts on a directory of devfs: `ptyfs` on `/dev/pts` and
`shmfs` on `/dev/shm`. vtreefs keeps a mount point flag on the directory
until VFS lets go of the directory at the unmount.

## Stages

| Stage | Work | Test |
|---|---|---|
| F1 | devfs server, the rules, the disks, `vfs.dmap` in VFS. Done. | `regress`: `devfs.sh` |
| F2 | `/etc/rc.minix` mounts devfs on `/dev`. The rc files, `rs.lwip`, `vndconfig` and the harness use majors and the FreeBSD names; `fstab` uses `/dev/minix`. Mount points in vtreefs. Done. | `regress`: `devfs.sh`, `mount_symlink.sh`; all suites |
| F3 | A new partition table gives new nodes at the next lookup. Done. | `posix`: `testvnd.sh` |
| F4 | libfbsdkpi gives the `make_dev(9)` nodes (`drm/*`, `dri/*`) to devfs, in place of rules. Done. | `fbsdkpi`: `drmtest.sh`, `i915.sh` |
| F5 | The rules of FreeBSD `devfs.rules` (mode and owner by a pattern). | |
| F6 | The installer (`minix-install(8)`) finds the disks with `lsblk` and uses the FreeBSD names. Done. | `install` suite |
