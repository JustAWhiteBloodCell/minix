# The root file system

MINIX-CS starts from a root file system on UFS2. This document tells which
parts of the system know the type of the root file system, and what a change
to a different type (for example ZFS) must change.

## The parts

| Part | File | What it does with the root file system |
|---|---|---|
| Boot RAM disk | `minix/drivers/storage/ramdisk/rc`, `Makefile`, `proto` | Finds the root device, finds its type with `rootprobe -r`, checks it with `fsck_ffs -p` or `fsck_mfs -p`, and mounts it on `/`. The RAM disk has the file servers (`mfs`, `ufs`) and the check programs. |
| `rootprobe(8)` | `minix/commands/rootprobe` | `-r DEVICE` writes the type of a file system that can be the root file system (`mfs`, `ufs`). |
| `mount(8)` | `minix/commands/mount` | Finds the type of the file system from its superblock if `-t` is not given. |
| `/etc/rc.minix` | `etc/rc.minix` | Mounts devfs on `/dev`, checks and mounts the file systems of `/etc/fstab` (not `/`). |
| Shutdown | `pm_reboot()`, `unmount_all()` in `minix/servers/vfs` | Unmounts all file systems, also `/`. Thus UFS is clean after a shutdown. |
| Installer | `minix/commands/minix-install` | Makes the partitions (type `a5` for UFS), `newfs -L root`, and copies the system. `/boot` is ext2: GRUB does not read the root file system. |
| Disk images | `releasetools/x86_hdimage.sh`, `image.functions` | Make `/`, `/usr` and `/home` with the host tool `nbmakefs -t ffs -o version=2` from mtree specifications (`create_specs`, `make_ufs`). |
| GRUB of the images | `harness/mxh/build.py` | The writable disk image (`mxh build qcow2`) has GRUB in `/boot` of the root file system: the core image needs the module `ufs2`. |
| Harness readers | `harness/mxh/ufs.py`, `mfs.py`, `fuse.py` | `mxh fs` and `mxh mount` read UFS and MFS of node disks and images. |

## The boot

1. GRUB loads the kernel and the boot modules. One module is the memory
   driver with the boot RAM disk (MFS).
2. The RAM disk starts the disk driver and finds the root disk
   (`rootdisksig`) and the root partition (`rootdevname`).
3. `rootprobe -r` reads the superblock and gives the type.
4. `fsck_ffs -p` (UFS) repairs the file system if it is not clean. The `ufs`
   service mounts a file system that is not clean only for reading.
5. `mount` starts the file server from the RAM disk and mounts the root
   file system. Then `/etc/rc` of the root file system runs.

## What we learned

* **The RAM disk must have the file server and its check program.** The
  file server of the root file system runs from the RAM disk binary. Its
  configuration is in `/etc/system.conf` of the RAM disk.
* **A crash leaves UFS not clean.** UFS marks a file system as not clean
  while it is mounted for writing. Without the check in the RAM disk, the
  root file system is read-only after a power cut. The `ufs` suite has the
  check "after a power cut, the boot repairs the UFS root file system".
* **Host tools must make what the file server accepts.** The FreeBSD UFS
  code checks the superblock strictly (`validate_sblock()` in
  `ffs_subr.c`). NetBSD `makefs` put the superblock of UFS2 at byte 8192;
  FreeBSD accepts it only at byte 65536. The regress check `ufs_root.sh`
  checks the file systems of the image.
* **The root file server also serves raw block devices.** VFS sends the
  I/O of each block device that is not mounted to the file server of the
  root file system. Thus `dd` on `/dev/md0` or on the whole disk goes to
  the root server. The UFS service reads and writes such devices with
  `service_dev_raw()` in `minix/lib/libfbsdvfs/host.c`. A new root server
  must do the same. The regress check `root_bdev.sh` checks this.
* **`makefs` makes only the inodes that it needs.** Without a density
  option, the file systems of the image have almost no free inodes, and
  the first large copy gives `ENOSPC`. `make_ufs` gives `density=8192`.
* **`makefs` writes inodes out of order.** UFS2 initializes inode blocks
  lazily. `makefs` must initialize all inode blocks up to the block of each
  inode that it writes, or it zeroes inodes that it wrote before. The host
  test `test_all_inodes_written` in `harness/tests/test_ufs.py` checks
  this, and the power-cut check of the `ufs` suite finds the damage with
  `fsck_ffs`.
* **Keep `/boot` apart from the root file system.** The installer puts the
  kernel and GRUB on ext2. Thus GRUB does not need to read the root file
  system, and a new root type does not change the boot loader.
* **Device numbers.** The device nodes in `/dev` of the root file system
  are used before devfs is mounted. `nbmakefs` writes the device numbers of
  the mtree specification (`device=0x...`): MINIX numbers.
* **The installer copies the running system.** It does not need a host tool:
  it uses `newfs` and `pax` on MINIX.
* **Clear the old signatures.** `newfs` does not write the first 64 KB of
  the partition. A superblock of MFS or of UFS1 that stays there makes
  `rootprobe` find the old file system type. The installer writes zeros to
  the start of each partition before `newfs` (`clear_start` in
  `minix-install.sh`). The `install` suite installs over an MFS root and
  checks that `rootprobe` gives `ufs`.
* **Block drivers stay until their last close.** At shutdown, all processes
  get SIGTERM before the root file system is unmounted. A disk driver that
  stops at SIGTERM loses the last writes of the root server. `usb_storage`
  and `xhci` stop only when no disk is open. The `qcow2-boot` suite checks
  that the shutdown has no disk write error.
* **VFS owns the mounts.** When a disk goes away, FreeBSD UFS unmounts the
  file system itself (`ffs_fsfail_cleanup()`). In MINIX, only VFS can
  unmount. The UFS service sends the unmount to VFS
  (`fbsdvfs_fsfail_unmount()`), keeps the mount, and gives errors until
  VFS unmounts it. The `usb` suite pulls a stick with a mounted UFS file
  system.
* **Port I/O into pages that are not present.** The IDE driver reads the
  disk with port I/O into the pages of the file server. The kernel must
  bring in these pages first (`do_sdevio.c`). The large buffers of a new
  file server can find such kernel paths.
* **Ported tools need POSIX signals.** FreeBSD `dump` signals its workers
  while they read their command sockets, and expects `SA_RESTART`. The
  regress check `sa_restart.c` checks it. The `zfs` and `zpool` tools of
  FreeBSD can need more such capabilities.
* **A changed `-D` option does not rebuild the object.** The build does not
  rebuild an object when only its `CPPFLAGS` change. Delete the object
  after such a change (for example the redirects of the FreeBSD code in
  `minix/fs/ufs/Makefile`).
* **The UFS tools.** `newfs`, `fsck_ffs`, `tunefs`, `growfs`, `dumpfs`,
  `dump` and `restore` of FreeBSD work on the UFS root. The `ufs`
  suite checks them.

## A change to ZFS

The same parts change. These items are different for ZFS:

* **No check program.** ZFS has no `fsck`. The RAM disk must import the
  pool (`zpool import -N -R /`) before the mount. The pool must be imported
  with the name and the host ID that the installed system expects.
* **The root is a dataset, not a partition.** `rootdevname` gives a device.
  ZFS needs a boot option with the pool and the dataset (for example
  `rootfs=zfs:pool/ROOT/default`), and `rootprobe` must find the ZFS label
  of a partition (the labels are at the start and at the end).
* **Size of the RAM disk.** The ZFS service and the zpool tools are much
  larger than `ufs` and `fsck_ffs`. Check the memory limit of the computers
  that load the RAM disk from the network (`project-installer` notes:
  approximately 806 MB on the NUC).
* **No host tool.** There is no `makefs` for ZFS in the tree. To make disk
  images with a ZFS root, run MINIX-CS in QEMU and use the installer, or
  port `makefs -t zfs` of FreeBSD.
* **One server, many file systems.** The datasets of a pool use one file
  server (`RES_MULTIMOUNT`, see `docs/zfs.md`). `/usr` and `/home` become
  datasets, not partitions, and `/etc/fstab` changes.
* **GRUB.** GRUB reads only some pool features. Keep `/boot` on ext2.
* **Pool on removable disks.** A pool must stay imported when a disk goes
  away. ZFS suspends the pool (`failmode=wait`) and does not unmount. Thus
  the VFS unmount path of UFS does not apply. Check that the ZFS service
  does not block VFS while the pool is suspended.
* **Clear the labels.** ZFS has four labels: two at the start and two at the
  end of the partition. The installer must clear both areas
  (`zpool labelclear`), and also clear old UFS and MFS superblocks, so that
  `rootprobe` finds only one type.
* **Memory.** The ARC of ZFS uses much memory. Set a limit for the ARC
  (`vfs.zfs.arc_max`), because the NUC netboot RAM disk and the X server
  also need memory.
* **Migration.** To move an installed UFS system to ZFS, install to a new
  disk or partition, and copy the files with `pax`, or with `dump` and
  `restore` into a dataset. `zfs send` and `zfs receive` then replace
  `dump` and `restore`.
* **Shutdown.** ZFS must export or sync the pool at shutdown. `unmount_all()`
  unmounts the datasets; the pool needs a sync of its last transaction
  group.
