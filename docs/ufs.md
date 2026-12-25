# UFS

MINIX-CS has the UFS file system of FreeBSD 15 (UFS1 and UFS2) with its
programs. The code of FreeBSD is not changed: `sys/external/freebsd` has the
kernel files and `external/bsd/ufs` the programs. This document tells how to
use UFS, and how the file server works.

## Use

Make a file system on a partition, mount it, and check it after the unmount:

    newfs /dev/vtbd1s1
    mount -t ufs /dev/vtbd1s1 /mnt
    umount /mnt
    fsck_ffs /dev/vtbd1s1

`mount` finds the type of the file system if you do not give `-t`.

To try UFS without a disk, use the RAM disk `/dev/md0`. This makes one of
64 MB, and `ramdisk 0` gives the memory back after the unmount:

    ramdisk 65536
    newfs /dev/md0

| Program | Use |
|---|---|
| `newfs` | Makes a file system: UFS2, or UFS1 with `-O 1`. `-L` sets the label. |
| `fsck_ffs` | Checks and repairs a file system that is not mounted. |
| `tunefs` | Shows (`-p`) and changes the parameters of a file system. |
| `dumpfs` | Shows the superblock and the cylinder groups. |
| `growfs` | Makes a file system larger after its partition became larger. |
| `fsdb`, `clri`, `ffsinfo`, `fsirand` | Examine and change a file system by hand. |

If the computer stops before the unmount, the file system is not clean. The
file server then refuses to mount it for writing (`mount -r` is possible). Run
`fsck_ffs` first.

## The parts

| Part | Content |
|---|---|
| `minix/fs/ufs` | The service `ufs`: `sys/ufs` of FreeBSD and `main()`. |
| `minix/lib/libfbsdvfs` | The VFS of FreeBSD for a file server. A different file system of FreeBSD can use it also. |
| `minix/lib/libfbsdkpi` | The kernel programming interface of FreeBSD (`device-model.md`): locks, threads, memory, `uma(9)`. |

`libfbsdvfs` has two parts, as `libfbsdkpi`. The FreeBSD part uses the
kernel headers of FreeBSD, and the host part the headers of MINIX-CS. The
file `fbsdvfs_host.h` is the interface between them.

| File | Content |
|---|---|
| FreeBSD: `vfs_subr.c`, `vfs_mount.c`, `vfs_vnops.c`, `kern_lock.c`, ... | The vnodes, the mount points and `lockmgr(9)`. |
| `bio.c` | The buffer cache (`buf(9)`), with 1/8 of the memory of the computer. |
| `geom.c` | The disk: a queue of asynchronous transfers in the order of the disk, with 4 threads that join neighbors into one transfer. |
| `server.c` | The requests of VFS as vnode operations. |
| `service.c` | The threads and the messages of the file server. |
| `mapcache.c` | The pages of mapped files. |
| `host.c` | The memory and the transfers of the disk (libbdev). |

## Threads

The server is not tied to a CPU. The threads of its receive pool
(`service-threads.md`) receive the requests of VFS, do them and send the
replies. The kernel gives a request to the thread on the CPU of the sender.
Requests for different files run at the same time: the locks are those of
FreeBSD (a lock for each vnode, each buffer and each cylinder group map).
The leader does only the mount, the unmount and the messages that are not
requests.

`libbdev` has a lock for its tables and the grants of the process. It
releases the lock while a request is at the driver, thus more than one
transfer can be in progress.

These parts still run one at a time:

* VFS runs its own code in one thread at a time (the VFS lock).
* The critical sections of the shim are one lock. They are short.

## Mapped files

VM maps files with the pages of its own cache, and the buffers of the file
server have other memory. `mapcache.c` keeps the two the same: a write request
also changes the page of VM, and a change through a shared mapping goes to the
file system before a read request, `msync(2)`, `munmap(2)` or a sync.

## Limits

* The server does not have soft updates and journals. A mount for writing
  clears the flag of soft updates that newfs sets: with the flag, `fsck -p`
  after a power cut expects only the damage of soft updates, and stops.
  Metadata writes that give the order on the disk are synchronous.
* The server does not have snapshots, quotas, ACLs and extended attributes.

## Speed

Times in seconds on QEMU (4 CPUs, 4 GB, an NVMe disk with `cache=none`),
with `harness/guest/ufs/bench.sh`: the same operations on MFS, UFS and ZFS
(`compression=off`), on the same disk. The compile test uses a C file of
10 lines.

| Operation | MFS | UFS | ZFS |
|---|---|---|---|
| Write 256 MB (64 KB blocks) | 2.9 | 1.0 to 1.8 | 0.8 to 3.8 |
| Read 256 MB after a new mount | 2.7 | 0.7 to 0.8 | 1.5 to 2.0 |
| Write 32 MB (8 KB blocks) | 0.4 to 0.5 | 0.2 | 0.3 to 0.5 |
| Make 2000 empty files | 0.1 to 0.2 | 0.9 | 0.2 |
| Remove the 2000 files | 0.04 to 0.09 | 0.4 | 0.1 |
| Copy `/usr/include` | 0.7 to 1.6 | 2.5 to 2.7 | 0.7 to 1.0 |
| Remove the copy | 0.15 | 1.0 to 1.1 | 0.3 |
| Compile a small C file 20 times | 1.3 to 1.4 | 1.4 to 1.5 | 1.4 to 1.5 |

UFS is the fastest for large files. It is the slowest for the operations
on many small files, because its metadata writes are synchronous (no soft
updates). On the T480 (SATA SSD), UFS writes 29 to 34 MB/s with 64 KB blocks.

The buffer cache asks VM for the free memory only when it has used a budget
that the last answer gave (`fbsdvfs_host_mem_low()`). A request for each new
buffer made UFS write 3.6 MB/s with 3.5 GB of memory (check
`ufs/vm_info.sh`).

## The root file system

The installer and the disk images put the root file system on UFS2. The boot
RAM disk has the `ufs` service and `fsck_ffs`. See `root-filesystem.md`.

## Tests

`harness/bin/mxh test NODE --suite ufs` runs the checks in `harness/guest/ufs`: the
programs, the file operations on UFS1 and UFS2, and processes that use the
file system at the same time. After each unmount, `fsck_ffs` must find no
error.
