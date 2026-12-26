# ZFS: design

This document tells how MINIX-CS gets ZFS. ZFS is the north star for the disks
of MINIX-CS (`roadmap.md`). The section "Proof" gives the measurements that
this design uses.

## Status

`external/cddl/openzfs` has OpenZFS. The amd64 build makes:

* the service `/usr/service/zfs` (`minix/fs/zfs`), with the kernel module;
* `zpool` and `zfs`, and `zdb`, which examines a pool;
* `ztest`, which does random operations on a pool of files.

Pools, mirrors, RAID-Z, scrub, snapshots, rollback, export, import and mounts of
many datasets work. The limits are:

* GRUB and the kernel are on the ext2 partition `/boot`, not on the pool.
* The root pool has one disk. `zpool attach` can add a mirror after the
  installation.

`harness/bin/mxh test NODE --suite zfs` tests ZFS. The `install` suite installs
the system on ZFS and starts it from the pool.

### Install on ZFS

`minix-install -f zfs` (or the answer `zfs` to the question about the file
system) makes the pool `zroot` on the partition for `/`. The dataset
`zroot/ROOT` is `/`, and `zroot/home` is `/home`. The datasets share the space
of the pool. The installer exports the pool at the end.

At the start, the boot RAM disk finds the pool with `rootprobe -r` and
`rootprobe -z`. It starts the `zfs` service, imports the pool with `zpool
import -f` (the RAM disk has no host ID), and mounts the dataset as `/`. The
boot option `zfsroot` gives a different dataset, for example
`zfsroot=zroot/ROOT2`. The default is `POOL/ROOT`. `/etc/init.d/zfs` then
mounts the other datasets of the pool. At the stop, it unmounts all datasets
but `/`.

### Use

```
zpool create tank mirror /dev/ada1 /dev/ada2    # erases the disks
zfs snapshot tank@monday
zpool status
```

`zpool` and `zfs` start the service. `/etc/zfs/zpool.cache` has the pools of the
computer. At the start of the system, `/etc/init.d/zfs` imports them and mounts
the datasets.

ZFS writes the ID of the computer (`gethostid(3)`) to a pool, to find out that a
different computer uses it. `/etc/init.d/hostid` makes the ID with a random
number at the first start, and keeps it in `/etc/hostid`.

### Build without ZFS

ZFS has many files. `harness/bin/mxh build --no-zfs` leaves out the libraries,
the programs and the service; the variable is `MKZFS=no` in `mk.conf` or the
environment. All other parts of the system stay the same.

## Goals

* A pool on one or more disks, with checksums, compression, mirrors, RAID-Z,
  snapshots, clones, and `zfs send` and `zfs receive`.
* The programs `zpool`, `zfs` and `zdb`, with the same options as on FreeBSD.
* Pools that FreeBSD and Linux can import, and the opposite.
* Requests that run in parallel on all CPUs (`service-threads.md`).
* A computer that starts from ZFS.

Volumes (`zvol`), encryption, `zfs share` and jails come later, or not at all.

## Source

OpenZFS 2.4.4, from FreeBSD 15.2: `sys/contrib/openzfs`, and the build files in
`sys/modules/zfs` and `cddl`.

* `sys/external/freebsd/VERSION` gives the same version of FreeBSD. UFS, the
  drivers and ZFS then have one version of the kernel interface, and one
  import updates all of them.
* FreeBSD keeps the parts of OpenZFS for its kernel in the same tree
  (`module/os/freebsd`).
* The illumos and NetBSD versions of ZFS are older, and have fewer features.
  They are not candidates.

The code stays without changes, as for UFS. It goes to
`external/cddl/openzfs/dist`. An import script and a file list select the
files, and leave out `module/os/linux`.

### License

OpenZFS has the CDDL 1.0. The CDDL applies to each file: MINIX-CS must give
the source of the CDDL files, and its other files keep their license.
`external/cddl` already has CDDL code (DTrace).

* The CDDL and the GPL conflict. MINIX-CS does not link ZFS with GPL code.
  The ZFS service is a process of its own.
* `module/os/linux/spl` has the GPL, and also two headers for the FreeBSD
  kernel (`sys/kstat.h` and `sys/sunddi.h` in `include/os/freebsd/spl`).
  `external/cddl/openzfs/import.sh` leaves them out, and stops if a file with
  only the GPL comes in. It also has the list of the other parts that it leaves
  out. The service has its own version of the two headers.
* Some files have other licenses (Zstandard, Lua, LZ4, Skein, assembly code
  for AES and SHA-2). The import keeps the `THIRDPARTYLICENSE` files.

## Structure

    zpool, zfs (libzfs)          user programs
        | ioctl /dev/zfs             | open, read, write
        v                            v
       VFS -------------------------+
        |
        v
    service zfs: one process for all pools
        requests of VFS (libfbsdvfs)      /dev/zfs (libfbsdkpi)
        module/os/freebsd/zfs             vnodes, znodes, ioctls
        module/zfs                        ARC, DMU, SPA, ZIO
        vdev_minix.c                      disks, through libbdev

One service has all pools. The ARC, the threads of ZFS and the state of a pool
are for all datasets of the pool, thus one process for each mount is not
possible.

### The kernel module on the FreeBSD shim

There are two ways to run the ZFS code in a process:

| | `libzpool` (user emulation of OpenZFS) | The FreeBSD kernel module on `libfbsdkpi` |
|---|---|---|
| Pools, datasets, objects | Yes | Yes |
| Files and directories (ZPL) | No: `libzpool` does not have it | Yes: `zfs_vnops_os.c` and others |
| `/dev/zfs` for the programs | No | Yes: `zfs_ioctl_os.c` |
| Assertions | On, slow | As in a FreeBSD release |

The service uses the kernel module. `libzpool` is for `zdb` and `ztest`, and
tests the system below ZFS.

### What `libfbsdvfs` already has

ZFS uses these parts as UFS does: the vnodes, the mount points, `lockmgr(9)`,
the requests of VFS as vnode operations (`server.c`), the threads of the
receive pool (`service.c`), the credentials, the name cache, and the pages of
mapped files (`mapcache.c`). `libfbsdkpi` has the threads, locks, task queues,
`uma(9)` and character devices.

ZFS does not use the buffer cache (`bio.c`): it has the ARC.

### The parts that the service adds

| Part | In MINIX-CS |
|---|---|
| Disks (`vdev_geom.c`, `g_*`) | `vdev_minix.c`, with the disk drivers through `libbdev` |
| Files as disks, `zpool.cache` | `file.c` |
| The credentials of a request of `/dev/zfs` | The user, the group and the groups of the caller (`compat.c`) |
| Jails (`prison_*`) | One jail for the system |
| Pages of mapped files (`vm_page_*`) | `mapcache.c` of `libfbsdvfs`. The page functions of `zfs_vnops_os.c` stay without use |
| `opencrypto` | Functions that give an error (`crypto.c`) |
| Volumes (`zvol_os.c`) | Functions that give an error (`zvol_minix.c`) |

### Mounts and names

The source of a mount is the name of a dataset, not a disk. `zfs mount` calls
`mount(2)` with `MS_SOURCE`: VFS then gives the name to the running service.
`umount(8)` does not stop the service, which also has `/dev/zfs` and the
pools.

VFS knows a file by its number. `libfbsdvfs` has a table of the files that VFS
holds, because `VFS_VGET(9)` of ZFS does not find a file without a name. The
directories `.zfs` and `.zfs/snapshot` have the numbers that OpenZFS uses on
Linux: on FreeBSD they have the numbers 1 and 2, and a file can also have the
number 2.

## Changes to MINIX-CS

### 1. More process slots

Done. PM, the kernel, VFS and VM have a table of 1024 slots (`_NR_PROCS`) for
all processes and all threads. ZFS makes many threads, and more on a computer
with more CPUs: with 1 CPU the proof works with 256 slots, with 4 CPUs
`pthread_create(3)` fails.

* The tables have a fixed size. 1024 slots use approximately 28 MB more memory
  after the start than 256 slots (node with 4 CPUs).
* A loop over the processes in the kernel and in PM reads only the slots in
  use (`minix/kernel/slots.h`, `FOR_EACH_PROC` in `minix/servers/pm/mproc.h`),
  thus `fork`, `exec` and signals take no more time than with 256 slots. Without
  this, `exec` takes almost two times as long.
* RS, DS and the other tables of services have `_NR_SERVICES` entries (256).
* The regress check `thread_many` makes 500 threads that wait at the same time.
* Each thread of a service has a privilege structure (`kernel-threads.md`).
  `_NR_SYS_PROCS` must stay equal to `_NR_PROCS`. This makes the kernel
  larger.
* The service also limits the threads of ZFS with its tunables
  (`zio_taskq_batch_pct` and others).

### 2. More than one mount for a file server

A pool has many datasets, and each one is a mount of the same service. VFS and
`libfsdriver` have this function:

* The service has the `fdr_mmount`, `fdr_munmount`, `fdr_mstatvfs` and
  `fdr_msync` functions (`<minix/fsdriver.h>`) in place of the functions for one
  mount. VFS selects the number of each mount (1 to 256), and the functions get
  it. The name of the dataset is the source of the mount (`MS_SOURCE`).
* The service puts the number of the mount in the upper 16 bits of the inode
  number that it gives to VFS (`FS_INO()` in `<minix/vfsif.h>`). The object
  number of ZFS has at most 48 bits. `st_ino` stays the object number.
* `libfsdriver` tells VFS with the `RES_MULTIMOUNT` flag that the server uses
  this format. `find_vmnt()` finds the mount from the endpoint and the inode
  number.
* The mount table of VFS has 1024 slots at the start (boot option
  `vfs_mounts`, at most `FS_MAX_MOUNTS`, 4096).
* The service refuses a second mount of the same dataset.
* Automatic snapshot directories (`.zfs/snapshot`) make mounts from the
  server. They come after the other steps.

### 3. Memory for the ARC

The ARC uses free memory, and gives it back when programs need it.

* Done: the zfs service sets `zfs_arc_max` to 1/8 of the memory (at least
  64 MB), as for the buffer cache of UFS. `malloc(9)` of the shim gives a page
  back to VM when all blocks of the page are free. libfbsdvfs sets the free
  targets of the page daemon of FreeBSD (`v_free_target`), and the ARC shrinks
  when VM has fewer free pages (`arc_available_memory()`).
* Done: VM sends a low-memory notification, and a page fault waits for
  memory (below).
* Done: the speed of ZFS compared with UFS and MFS: see "Speed" in
  `ufs.md`. ZFS is near MFS for small files, and near UFS for large files.

#### Low memory: a message from VM

1. A service asks VM for the notification with the call `VM_LOWMEM`
   (`vm_lowmem_notify()` of libsys; the configuration of the service must
   allow the VM call `LOWMEM`). The zfs and ufs services ask for it
   (`fbsdvfs_lowmem_notify()`).
2. When the pages that a user process can get go below the reserve of VM
   again (thus below twice the reserve in all), VM sends a notification to
   each service of the list (`ipc_notify()`: VM does not wait for a
   service). VM sends it again after the free pages went above a high mark,
   and each 1/10 s while page faults wait (`minix/servers/vm/lowmem.c`).
3. The service gets the notification in its main loop and runs the
   `vm_lowmem` event handlers. The ARC makes its target smaller by the
   missing free memory (`arc_lowmem()`), and its buffers go back to VM
   through `malloc(9)`. The buffer cache of libfbsdvfs gives back its free
   blocks and half of its clean buffers, but keeps 1/8 of its limit.
4. A page fault of a user process that gets `ENOMEM` waits in VM: the
   process stays in its page fault. VM tries the waiting page faults again
   after each free of memory and each 1/10 s, in turn. After 5 s without
   success, the page fault fails (SIGSEGV).
5. Test (`harness/guest/zfs/lowmem.sh`): read a file of half of the free
   memory from a pool, then a program writes the free memory and the file
   cache of VM, less 1/8 of the limit of the ARC. It must not get SIGSEGV.

The block cache of VM (`cache_freepages()`) gives memory back in
`alloc_mem_below()`, without a notification.

### 4. Disks

`vdev_minix.c` opens the block devices of a pool, and does reads, writes and
flushes with `libbdev`.

* A flush is necessary: ZFS is correct after a power failure only if the disk
  writes its cache when ZFS asks for it. The disk drivers have the request
  (`DIOCFLUSH`), but the file servers do not send it. `vdev_minix.c` sends it
  with `bdev_ioctl()`.
* When a disk goes, `devmand` tells the service, and the pool continues
  without the disk.

### 5. Vector registers

The kernel saves the FPU state with `FXSAVE`: SSE registers, not AVX. ZFS sees
that the system does not have `OSXSAVE`, and uses its SSE2 and SSSE3 code.
AVX2 makes RAID-Z, Fletcher and SHA-256 faster. It needs `XSAVE` in the
kernel, which is a separate work item.

### 6. Programs

* `zfs send -v` shows no progress: MINIX-CS has no `timer_create(2)`.
* `zpool` finds the disks of an import in `/dev`, and not in the list of GEOM.
* `lsblk` shows the type `zfs_member`, and `minix-install` gets ZFS as a
  choice.

### 7. Start from ZFS

The kernel and the boot modules stay on the ext2 partition `/boot`, thus GRUB
does not read the pool, and the pool can use all features. The boot RAM disk
has the `zfs` service and `zpool`. It imports the pool and mounts the root
dataset (see "Install on ZFS").

## Steps

Each step ends with a test in the harness, and is of use without the next one.

| Step | Work | Test |
|---|---|---|
| 1 | Import OpenZFS. `libzpool`, `zdb` and `ztest` | `ztest` runs for a fixed time with 1 and 4 CPUs. The `zdb` of Linux finds no error in a pool from MINIX-CS, and the opposite |
| 2 | More process slots (done) | A program with 500 threads. `posix` and `threads` suites. The time of `fork` and `exec` stays the same |
| 3 | More than one mount for a server (done) | A test server with 3 mounts and with 200: equal inode numbers, `stat`, rename between mounts, unmount, end of the server |
| 4 | The `zfs` service without mounts: `/dev/zfs`, `vdev_minix.c`, `zpool` | `zpool create`, `status`, `scrub`, `export`, `import` on virtual disks. A damaged disk of a mirror and of a RAID-Z |
| 5 | Files and directories | The checks of the `ufs` suite on ZFS, snapshots, clones, `send` and `receive` |
| 6 | Power failure (done) | QEMU stops while programs write. After each start, the pool has no error, and files with `fsync` are complete |
| 7 | Memory and speed (done) | The ARC gives memory back. Compare with UFS and MFS |
| 8 | Installer and start from ZFS (done) | The `install` suite with ZFS |

Steps 1, 2 and 3 do not depend on each other. Steps 2 and 3 touch PM and VFS:
agree with the agents that work there.

## Proof

These results are from a trial on 2026-12-22, with the C compiler and the
libraries of MINIX-CS, and OpenZFS without changes to its files. The trial used
a small directory of headers for the differences between NetBSD and FreeBSD.

**User emulation.** The 251 C files of `libzpool`, `libspl`, `libnvpair`,
`libavl` and `libicp` compile for MINIX-CS. A test program with them ran on a
node with 1 CPU and 3 GB:

| Action | Result |
|---|---|
| Make a RAID-Z1 pool in 3 files of 128 MB on MFS, with SHA-256 and LZ4 | Works |
| Write 64 MB of data that compress well, wait until they are on the disk | 1.0 s |
| Export, import in a new process, read and compare | All data correct, 0.3 s |
| Write 60 MB of random data over one of the files, then import and read | All data correct; ZFS repaired 3.4 MB on this disk |
| Scrub, then import and scrub again | No errors |
| `zdb` of Linux on the 3 files (`-bcc`) | All checksums correct, no leaks |
| The same program with 4 CPUs | Fails: no process slots for the threads |

The times are for one run. They do not tell the speed of ZFS on a disk.

**Damaged disks.** On a node with 4 CPUs, 100 MB of random data were on a pool
of virtual disks of 512 MB. After an export, 400 MB of random data overwrote
one disk of a mirror, and then of a RAID-Z of 4 disks. After the import all data
were correct, and the scrub repaired the disk. The `zfs` suite does this with
smaller disks.

**Power failure.** On a node with a RAID-Z of virtual disks, programs wrote files
and called `fsync`. The test stopped QEMU 6 times during the writes. After each
start, the import worked, each file with a completed `fsync` was there and
correct, and the scrub found no errors.

**`ztest`.** 3 of 3 runs of 60 s on a RAID-Z pass with 4 CPUs. Each run kills the
program some times and examines the pool with `zdb`.

## Risks

* The largest unknown is the behavior of the module on the shim for a long
  time and with little memory.
* ZFS uses more memory than MFS and UFS. A computer with less than 2 GB should
  use UFS.
* An error in a file system can destroy data. MFS stays the default until
  steps 6 and 7 pass, and the installer does not offer ZFS before that.
