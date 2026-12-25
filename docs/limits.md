# System limits

This document gives the fixed limits of MINIX-CS, compares them with
FreeBSD and Linux, and tells how to change them. The goal is limits that
are equal to or larger than those of FreeBSD and Linux, and boot options
for the limits that a person can need to change.

## How to change a limit

A limit with a boot option is a table that a server allocates when it
starts. Give the boot option on the kernel command line, for example
`vfs_files=65536`. With the harness, use
`mxh up --boot-opt vfs_files=65536 NODE`. A value that is not a number
gives the default. A value below the minimum or above the maximum gives
the minimum or the maximum, and the server writes a warning on the
console.

`sysctl kern.maxfiles` and `sysctl kern.maxvnodes` give the sizes of the
VFS tables. `getrlimit(RLIMIT_NOFILE)` and `ulimit -n` give the
descriptor limits of a process.

## Files and descriptors (VFS and PFS)

| Limit | Value | Boot option (minimum to maximum) | FreeBSD | Linux |
|---|---|---|---|---|
| Open files of all processes (filps) | 32768 | `vfs_files` (1024 to 1048576) | `kern.maxfiles`, from the memory (approximately 64000 for 2 GB) | `fs.file-max`, from the memory |
| Files in use and cached (vnodes) | 32768 | `vfs_vnodes` (1024 to 1048576) | `kern.maxvnodes`, from the memory | no fixed limit |
| fcntl(2) and flock(2) locks of all files | 16384 | `vfs_locks` (64 to 1048576) | no fixed limit | no fixed limit |
| Descriptors of a process, soft limit | 1024 | `vfs_nofile` (64 to the hard limit) | `kern.maxfilesperproc` | 1024 |
| Descriptors of a process, hard limit | 65536 | `vfs_nofile_max` (256 to 65536) | `kern.maxfilesperproc` | 4096 to 524288 |
| kqueues of all processes | 512 | `vfs_kqueues` (16 to 16384) | no fixed limit | no fixed limit (epoll) |
| kqueue events of all kqueues | 16384 | `vfs_knotes` (256 to 1048576) | no fixed limit | `max_user_watches`, from the memory |
| inotify descriptors | 512 | `vfs_inotify` (16 to 16384) | `vfs.inotify.max_user_instances` | `max_user_instances`, 128 for each user |
| inotify watches of all descriptors | 65536 | `vfs_in_watches` (1024 to 1048576) | `vfs.inotify.max_user_watches` | `max_user_watches`, 8192 to 1048576 from the memory |
| Open files in watched directories (inotify entries) | 4096 | `vfs_in_parents` (256 to 1048576) | no fixed limit | no fixed limit |
| `FD_SETSIZE` (select(2) of a program) | 1024 | none | 1024 | 1024 |
| Pipes and sockets of all processes (PFS inodes) | 16384 | `pfs_inodes` (64 to 1048576) | from the memory | `fs.file-max` |
| Files in use and cached in an MFS file system (MFS inodes) | 8192 | `mfs_inodes` (64 to 1048576) | not applicable | not applicable |
| Files in use and cached in an ext2 file system (ext2 inodes) | 8192 | `ext2_inodes` (64 to 1048576) | from the memory | from the memory |

A process can make its soft limit as large as its hard limit with
`setrlimit(2)`. Only root can make the hard limit larger, up to 65536.
`OPEN_MAX` in `<limits.h>` is the default soft limit (1024); a program
gets the limit of its process from `sysconf(_SC_OPEN_MAX)`.

The descriptor table of a process grows in chunks of 256 descriptors when
the process needs them. Thus a process with few descriptors uses little
memory. select(2) in VFS and poll(2) in libc take descriptors above
`FD_SETSIZE`: a program that gives larger sets to select(2) can use them.

The searches of the filp, kqueue and knote tables stop at the highest
entry that was in use. Thus a large table does not make the calls slower
until the system uses its entries.

## Other servers

| Limit | Value | Server | FreeBSD | Linux |
|---|---|---|---|---|
| Pseudo terminals | 256 (the first 64 also have BSD-style names) | PTY | no fixed limit | 4096 |
| UNIX domain sockets | 4096 | UDS | `kern.maxfiles` | `fs.file-max` |
| POSIX shared memory objects | 4096 | SHMFS | no fixed limit | no fixed limit |
| System V semaphore sets | 256 | IPC | 50 | 32000 |
| Semaphores in a set | 250 | IPC | 340 | 32000 |
| System V message queues | 1024 | IPC | 40 | 32000 |
| Messages in all queues | 16384 | IPC | 40 | no fixed limit |
| POSIX semaphores | 8192 | IPC | no fixed limit | no fixed limit |
| System V shared memory segments | 1024 | IPC | 192 | 4096 |

These tables are static. An entry that is not in use takes only its size:
a pipe gets its buffer, and a socket its receive buffer, only when it is
made.

## Processes and programs

| Limit | Value | FreeBSD | Linux |
|---|---|---|---|
| Bytes of arguments and environment of exec(2) (`ARG_MAX`) | 2 MB | 512 KB | 2 MB (a quarter of the stack limit) |
| Stack of the main thread | 8 MB | 8 MB | 8 MB |
| Processes and threads (`NR_PROCS`) | 4096 | `kern.maxproc`, from the memory | `pid_max`, 32768 to 4194304 |
| Process IDs | 0 to 29999 | 0 to 99999 | 0 to `pid_max` |
| Supplementary groups (`NGROUPS_MAX`) | 1023 | 1023 | 65536 |
| Bytes in a path (`PATH_MAX`) | 1024 | 1024 | 4096 |
| Bytes in a file name (`NAME_MAX`) | 511 | 255 | 255 |
| Bytes of an atomic pipe write (`PIPE_BUF`) | 32768 | 512 | 4096 |

PM and VFS keep one copy of each distinct list of supplemental groups,
with a reference count: 256 lists in PM and 512 in VFS. setgroups(2) gives
ENOMEM when PM has no free list. VFS sends to a file server only the groups
in use. A credential message of a UNIX domain socket (`LOCAL_CREDS`) and
the `kinfo_proc2` structure of `sysctl` hold the first 16 groups, as on
FreeBSD and NetBSD.

## Open items

These limits stay below those of FreeBSD or Linux. Each item tells why it
is not changed yet.

* `NR_PROCS` (4096). Each process and each thread has a slot. The kernel,
  PM, VFS, VM, MIB, IS and SCHED have static tables of `NR_PROCS` entries,
  and the boot processes get all of their memory at the start. A slot costs
  approximately 17 KB in all servers together (measured on amd64 SMP with
  1024 slots), thus 4096 slots use approximately 70 MB:

  | Server | Bytes for each slot | Largest tables |
  |---|---|---|
  | Kernel | 3200 | `proc`, `priv`, `fpu_state` |
  | PM | 4300 | `mpsigact`, `mpsigorigin`, `mproc` |
  | VFS | 6000 | `selecttab`, `fdtable`, `fproc` |
  | VM, MIB, IS | 2000 to 7000 each | copies of the kernel and PM tables |

  `NR_SYS_PROCS` (1024) is the number of system processes: the boot
  processes, the services and their threads. The privilege table has a
  bitmap of `NR_SYS_PROCS` bits for each entry, thus its size grows as the
  square of the value. The endpoint layout permits approximately 32000
  slots.

  The steps to more slots with less memory:

  1. Give the signal actions (`mpsigact`, `mpsigorigin`) only to the
     leader of a process: a thread uses the actions of its leader.
  2. Let IS and MIB allocate their copies of the tables when they need
     them.
  3. Then raise `NR_PROCS` and `NR_PIDS` (30000) to the values of FreeBSD.
* lwIP: the number of TCP, UDP and raw sockets is fixed when the system
  is built. The memory pools of lwIP grow with the number of TCP sockets.
* hgfs and vbfs (libsffs) have a fixed table of inodes.
* PM keeps the last 2 process slots for root only (`LAST_FEW`). When root
  uses all slots, for example with many forks, the system services cannot
  start new processes or threads, and the system stops to answer.
* The mount table of VFS has 256 entries (`FS_MAX_MOUNTS`). Each ZFS
  dataset with a mount uses one.
* The sizes of the PTY, UDS, SHMFS and IPC tables are fixed when
  the system is built.
