# devfs: the device file system on /dev

This document gives the design of `devfs`, the file system that MINIX-CS
mounts on `/dev`. `devfs` shows a device node only for a device that a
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
   `ahci_N`, `at_wini_N`, `nvme_N` or `mmc_N`), devfs opens each drive of
   the driver with libbdev. The open of a drive reads its partition table.
   devfs then gets the size of each partition (`DIOCGETP`), and adds a
   node for each drive and for each partition that has a size that is not
   zero. A disk gets the lowest free unit of its name.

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
| graphics | `dri/card0`, `dri/renderD128` | `dri/card0`, `dri/renderD128` |
| kernel log | `klog` | `klog` |

The slices of a disk are the four MBR partitions (`s1` to `s4`). The
MINIX sub-partitions in a slice are the BSD partitions `a` to `d`.

devfs does not have the MINIX names. Programs and scripts use the FreeBSD
names.

### Services and majors

`minix-service up ... -dev /dev/NAME` reads the major from the node. A
node of devfs exists only when its driver runs. Thus `/etc/rc` and
`/usr/etc/rc` start drivers with `-major N` (the majors of
`<minix/dmap.h>`).

## Stages

| Stage | Work | Test |
|---|---|---|
| F1 | devfs server, the rules, the disks, `vfs.dmap` in VFS. Done. | `regress`: `devfs.sh` |
| F2 | `/etc/rc` mounts devfs on `/dev`. The rc files start drivers with `-major`. `fstab`, the harness and the scripts use the FreeBSD names. | `smoke` and all suites with devfs on `/dev` |
| F3 | A new partition table gives new nodes: devfs probes the disk again. | `regress` |
| F4 | libfbsdkpi gives the `make_dev(9)` nodes (`dri/*`) to devfs, in place of rules. | `fbsdkpi` suite |
| F5 | The rules of FreeBSD `devfs.rules` (mode and owner by a pattern). | |

The state: F1 is done. The system does not mount devfs on `/dev` at boot
yet. A test mounts it on a different directory (`mount -t devfs none
DIR`).
