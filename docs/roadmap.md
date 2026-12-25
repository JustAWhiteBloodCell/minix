# MINIX-CS roadmap

MINIX-CS is the name of this MINIX 3 spin.

## North star

1. Debian/MINIX-CS: a Debian distribution that runs on the MINIX-CS
   kernel and servers, as Debian GNU/Hurd does on the Hurd.
2. Linux driver domains: MINIX-CS runs Linux in a virtual machine and gives
   the virtual machine some PCI devices, for example a wireless network
   adapter or a GPU. A MINIX-CS server shows the function of the device to
   MINIX-CS programs, for example as a network interface or as a display.
3. ZFS: the file system of MINIX-CS disks, ported from FreeBSD (OpenZFS).

## Design principles

1. Servers are not tied to CPUs. A system call of a user process must be
   able to run the code of the server on the CPU of the process, with
   little other work (no wait for a server thread on another CPU, no
   global lock). The servers must run in parallel on all CPUs. This rule
   sets the design of IPC without the big kernel lock
   (`ipc-without-bkl.md`), the locks of VFS and the locks of the other
   servers.
2. Keep all CPUs busy: a CPU must not wait for a lock or for a server
   while other work can run.

## Near goal

The LXQt desktop runs on MINIX-CS. See `lxqt-port-gaps.md` for the work
items.

## Work items

The items are in dependency order. An item can start before the items above
it are complete, if it does not need them.

| Item | Status | Needed for |
|---|---|---|
| QEMU harness (`harness/`) | Done | All items |
| virtiofs | Done | Fast builds and tests |
| Kernel threads (`kernel-threads.md`) | Open: stages 1 to 4 done | LXQt (Qt, GLib), Debian, all later items |
| amd64 port (`amd64.md`) | Done: stages 0 to 10, with SMP, memory above 4 GB and X11; PCID (D10) is open (row below) | Speed, Debian, VMs with large memory |
| Time without IPC: a shared time page (`amd64.md`, D11) | Done | Fast `clock_gettime()` for Qt and GLib event loops |
| PCID (`amd64.md`, D10) | Design done, with SMP | Fewer TLB flushes on each IPC |
| Thread park in the kernel (`kernel-threads.md`) | Done: `_lwp_park` and `_lwp_unpark` do not call PM; a thread that unparks and parks gives its CPU to the other thread | A responsive desktop: PM is not in the path of each request of i915 |
| Services with threads on all CPUs (`service-threads.md`) | In work: the receive pool of the kernel (stage 1), the pool threads on the CPUs of the clients (2) and the pool workers of the i915 shim (3) done; next: VFS (4), VM (5, `vm-threads.md`) | Graphics and file I/O on all CPUs |
| SMP without the big kernel lock | Not started; after the SMP port of amd64 | Kernel calls and IPC on all CPUs at the same time |
| Direct switch and IPC fast path (`amd64.md`, D12) | Done: reply-wait call and no implicit FPU in services (calls to PM 15 % and to VFS 42 % faster); a direct switch gives no gain (measured) | Fast IPC for all servers |
| Concurrent calls to PM (`amd64.md`, D13; `pm-threads.md`) | Done: threads, shared mode, signals without a stop, VM and SCHED calls without the lock, no fixed CPU | No short call waits behind fork or exec |
| Priority donation (`amd64.md`, D14) | Done | A responsive desktop under load |
| DTrace (`dtrace.md`) | Design done | Tracing on running nodes, harness checks, flight recorder in captures, performance work |
| Memory objects of VM, SHMFS, `shm_open`, `memfd_create`, `CDEV_MMAP` | Done (dma-buf descriptors open) | Graphics, Wayland, Qt, zero-copy IPC |
| DRM and graphics (`drm.md`) | Design done | LXQt with acceleration, Wayland |
| A current X.Org server (26.1) with `modesetting`, Mesa with `iris` (`xorg-update.md`) | In work: ports with meson (`mxh build ports`), libdrm 2.4.134, the `bochs` KMS driver for QEMU (stages 0 and 1) done; the X server 26.1 with `modesetting` runs on the Bochs device, with keyboard and mouse through evdev devices (`/dev/input/eventN`); next: i915, Mesa | 3D on Intel graphics, LXQt on a current X server, Wayland later |
| Device model and FreeBSD driver shim (`device-model.md`) | In work: registry events and PCI tree done; `libfbsdkpi` with kobj, newbus, mutexes, sleep, kernel threads, taskqueues, callouts, a PCI bus with memory BARs and interrupt threads, and `bus_dma`; `liblinuxkpi` with the core of LinuxKPI, a Linux PCI driver for `edu`, and character devices (L2 to L4); pages, VM objects and `mmap` of devices (L5); the DRM core with PRIME and `firmware(9)` (L6.1); the i915 service (L6.2), which on an Intel NUC (Skylake) sets a mode with page flips (`drmshow`) and runs batch buffers on the render and blitter engines (`gemexec`); HDA audio (NetBSD `hdaudio`); next: the tests of i915 on the T480 | i915 and HDA on the ThinkPad T480 |
| NVM Express driver (`minix/drivers/storage/nvme`) | Done: one I/O queue, 8 commands at the same time, PRP lists, pin interrupt; a node can boot from it (`mxh up --root-bus nvme`) | The SSD of the T480 and of new computers |
| USB image with the root file system in RAM (`mxh build usb`) | Done: GRUB for BIOS and UEFI, no disk driver (`disks=no`); boots to the login prompt and to X on an Intel NUC (NUC6i7KYK); its I219-LM Ethernet (e1000) gets a DHCP lease | First tests on the T480 |
| A writable disk image (`mxh build qcow2`): a qcow2 image with GRUB, the root file system on the disk (changes stay), to start in QEMU, libvirt or other hypervisors | Done: GRUB for BIOS and UEFI, root, `/usr` and `/home` in 13 GB; boots from IDE, SATA, virtio and NVMe (`qcow2-boot` suite) | Tests by hand on a persistent system |
| UEFI boot (`amd64.md`, D2): GRUB for UEFI in the USB image, the disk image and on installed disks, a text console on the frame buffer, and the messages of a kernel panic on it | Done in QEMU with OVMF (the suites `usb-boot`, `qcow2-boot` and `install`). Open: a test on a real computer, the network boot and Secure Boot | Computers without legacy (CSM) boot |
| USB keyboards and pointers (`minix/drivers/usb/xhci`) | Done: xHCI host controller, devices on the root hub ports, HID boot keyboards, pointers from the report descriptor (relative and absolute, `INPUT_ABS_MAX`), key repeat, hot-plug | Input on computers without PS/2, the JetKVM; next: external hubs |
| USB mass storage on x86, with hot-plug | Done: xhci serves the USB driver protocol of libusb (control and bulk transfers) and adds the devices to devman; devmand starts `usb_storage`; devfs names the disks `da0`, `da1` and so on. Tested in QEMU (`usb` suite) | USB sticks and disks; next: test on the NUC, more than one disk for each `usb_storage` |
| Sound: NetBSD HD Audio and `audio(4)` (`audio.md`) | In work: play, record, mixing and select work in QEMU (steps 1-3); the T480 (step 4) next | Sound on the T480 and in QEMU |
| Battery and AC power of laptops: the ACPI service reads the batteries (`_BIF`, `_BIX`, `_BST`) and the AC adapter (`_PSR`) through the embedded controller, and gives them as the FreeBSD sysctls `hw.acpi.battery.*` and `hw.acpi.acline` and the FreeBSD ioctls of `/dev/acpi`; `apm(8)` shows them | In work: the ACPI service, `/dev/acpi`, `apm` and the `battery` suite work in QEMU, also `acpiconf`, UPower and the battery icon of `lxqt-powermanagement` (FreeBSD packages); next: the T480 | Battery state on the T480 and in the LXQt panel |
| Items of `lxqt-port-gaps.md` | Open: items 1 to 5 and 7 done | LXQt |
| `kqueue` | Done (open items below) | LXQt (GLib, libevent), Debian |
| Job control: process groups in sessions, the foreground process group of a terminal | In work: `setpgid`, `tcsetpgrp`, Ctrl+C, Ctrl+Z and stop signals work (open items below) | ksh, bash, Debian |
| `epoll`, on top of `kqueue` | Not started | Linux programs, Debian |
| `lsblk`: a list of the disks, partitions and their mount points (from devfs, `/dev/minix` and the mount table) | Done: `lsblk(8)` with the columns and options of Linux lsblk, the file systems MFS, ext2, ISO 9660, UFS and FAT (open items below) | Use of the disks on real computers, the installer (devfs F6) |
| UFS from FreeBSD: the file system server and the utilities (`newfs`, `fsck_ffs`, `tunefs`, `dumpfs`, `growfs`), so that a user can make and repair UFS disks easily | Done: the FreeBSD 15 programs and the `ufs` service, with UFS1 and UFS2 (`ufs.md`). Open: soft updates and journals, start from UFS | Disks on real computers, the installer; a step to ZFS |
| An installer (`minix-install(8)`): from the USB image or the network boot, partitions a disk, makes the file systems, copies the running system and installs GRUB for BIOS and UEFI | Done for IDE, SATA, NVMe and virtio disks (the `install` suite) | MINIX-CS on real computers |
| ZFS (`zfs.md`): OpenZFS from FreeBSD, with `zpool`, `zfs` and `zdb` | Design done; a trial of the ZFS core makes, reads and repairs a pool on MINIX-CS. Next: import OpenZFS with `ztest`, more than one mount for a file server | The north star for disks; start from ZFS, the installer |
| NetBSD binary compatibility: a system call shim that runs NetBSD/amd64 programs without changes (design document first) | Not started | NetBSD packages without a port, a list of the gaps for Firefox |
| FreeBSD binary compatibility (`freebsd-compat.md`): a shim in the process runs FreeBSD/amd64 programs and packages without changes, as the Linuxulator does on FreeBSD | Design done; not started. Needs wait and wake in the kernel and `exec` with threads | FreeBSD packages (Qt, LXQt, Firefox) without a port |
| A list of what Firefox needs and MINIX-CS does not have (system calls, libraries, kernel functions) | Not started; after the design of the NetBSD shim | Firefox on MINIX-CS |
| Service manager: OpenRC 0.64 (`external/bsd/openrc`) | Done: `/etc/rc` starts the MINIX system services through RS, then OpenRC starts the daemons (runlevels `boot` and `default`); the `networking` service starts dhcpcd on each Ethernet interface; the directory-relative calls (`openat`, `fstatat`, `unlinkat` and the other `*at` calls) through the VFS call `VFS_AT` (open items below) | Daemons of LXQt and Debian, networking at boot on real computers |
| Safe C library calls (`safe-c-calls.md`): `strlcpy`, `snprintf` and `strtonum` in MINIX-CS code, the compiler refuses the unsafe calls, and the stack protector and `_FORTIFY_SOURCE` for imported code; the level to reach is OpenBSD | In work: the five defects that the review found are corrected; next: the compiler gate | The security of all services and programs |
| Hardware crypto acceleration (notes below) | Not started | Fast TLS, SSH and disk encryption; less CPU time for the desktop |
| Packages and updates (`packaging.md`): `pkg` of FreeBSD for the base system and other software, a CI that publishes signed packages, builds that use them | Design done, not started. Debian/MINIX-CS keeps dpkg and APT | Updates on real computers, faster builds, LXQt as packages |
| A C library and toolchain that Debian can use | Not started | Debian, with dpkg and APT |
| VFS recovery after a crash: VFS keeps a copy of its state (the open files, the file positions, the select and lock state) out of its memory, and a new VFS takes the copy, so that RS can start VFS again and the processes continue. The MINIX 3 recovery research (checkpoints, the state transfer of live update) is the start point | Not started (do not start without approval). Before it: a broken state that one process causes ends that process, not VFS; the `stress` suite finds races | A system that continues after a defect in VFS |
| Hardware virtualization (VT-x, AMD-V) and IOMMU (VT-d, AMD-Vi): bhyve of FreeBSD (`bhyve.md`) | Design done; port not started | Linux driver domains |
| Servers that use devices in a Linux virtual machine | Not started | Linux driver domains |

## Open items of kernel threads

Kernel threads are a base for most later items. These parts are not
complete:

1. `ptrace` in a thread.
2. `_lwp_suspend` and `_lwp_continue`.
3. `dlclose` of a shared object that has registered `thread_local`
   destructors is not detected. rtld needs a reference count for each
   object (`__dl_cxa_refcount`).

libpthread is the NetBSD code without changes for MINIX.

## Open items of shared file mappings

Writable `MAP_SHARED` mappings of disk files map the pages of the block
cache. The first write to a page sends a poke request (`REQ_POKE`) to the
file system: the file system gives the page a disk block and marks the
block dirty. `msync(2)`, `munmap(2)` and the exit of the process poke the
written pages again. These parts are not complete:

1. Only MFS implements `REQ_POKE`. ext2 gives `ENODEV` for a writable
   shared mapping.
2. A page that a process wrote stays `PBF_DIRTY` until VM frees it. Each
   `msync` pokes all the written pages of the range again.
3. A truncate of the file under a mapping does not remove the pages from
   the mapping, and an access past the new end does not give `SIGBUS`.
4. `write(2)` from a buffer that is a shared mapping of the same file can
   wait for itself: the poke or peek of VM needs the lock of the file
   descriptor that `write(2)` holds. The peek of read-only mappings has
   the same issue.

## Open items of OpenRC

OpenRC starts the daemons and the user-level services. The MINIX system
services (servers, drivers, lwip) stay with RS and `minix-service`:
`/etc/rc.minix` starts them before OpenRC. The service scripts are in
`/etc/init.d`, their settings in `/etc/conf.d`. These parts are not
complete:

1. The state directory of OpenRC (`/libexec/rc/init.d`) is on the root
   file system. MINIX-CS has no tmpfs: `/etc/rc` removes the state of the
   last boot.
2. `supervise-daemon` and `rc_logger` are not tested.
3. The pkgsrc daemons have NetBSD `rc.d` scripts. `/etc/rc.subr` and
   `rcorder` stay for them, but the boot does not start them. A daemon
   from pkgsrc needs an OpenRC script in `/etc/init.d`.
4. `/etc/rc.local` and `/etc/rc.shutdown.local` are not read. Put local
   commands in `/etc/local.d/NAME.start` and `/etc/local.d/NAME.stop`.

## Open items of `kqueue`

1. `EV_CLEAR` on a descriptor event is level-triggered.
2. `NOTE_REVOKE` is not available: MINIX has no `revoke(2)`.
3. After `kevent` reports a descriptor event of a device or a socket, the
   next `kevent` call asks the driver again. Until that call, `select` on
   the kqueue does not see the descriptor.

## Open items of job control

PM keeps the session and the process group of each process. `setpgid(2)`
puts a process in a group of its session. The terminal drivers (`tty`,
`pty`) keep the foreground process group of the terminal
(`tcsetpgrp(3)`). The interrupt, quit, suspend, status and window size
signals go to that group. PM sends them only to a group in the session of
the terminal.

`SIGSTOP`, `SIGTSTP`, `SIGTTIN` and `SIGTTOU` stop a process and its
threads: PM stops each slot in the kernel as for a debugger (`T_STOP`).
`wait4(2)` with `WUNTRACED` reports the stop, and the parent gets
`SIGCHLD`. `SIGCONT` continues the process; then the signals that came
while it was stopped go to it. `wait4(2)` with `WCONTINUED` reports the
continue. The terminal stop signals do nothing to a
process of an orphaned process group. sh and ksh use job control:
Ctrl+Z, `jobs`, `bg` and `fg` work. Without a foreground group (no shell
with job control), Ctrl+Z does nothing.

A process in the background that reads its controlling terminal gets
`SIGTTIN`. A process that changes the terminal settings, the foreground
group or the window size, or that writes with `TOSTOP`, gets `SIGTTOU` (PM
call `srv_job_access()`). If the signal stops the process, the terminal
driver keeps the request until the group of the process is the foreground
group. When `SIGCONT` continues the process, PM tells the driver
(`mp_job_driver`), and the driver checks the request again: in the
background (`bg`), the process gets the stop signal again. The driver
also tells PM the foreground group (`srv_set_foreground()`): PM keeps it
for the session, and the `kern.proc` sysctl of MIB gives it (`p_tpgid`).
These parts are not complete:

1. A debugger that continues a slot with `ptrace(2)` also continues it
   when a stop signal stopped the process.

## Open items of disks

1. VFS sends the block I/O of a device that is not mounted (`partition`,
   `mkfs`, `fsck`, `lsblk`) to the root file system. If the image of a
   `vnd` disk is on the root file system, this I/O stops the system: the
   root file system waits for `vnd`, and `vnd` waits for the root file
   system to read the image. Put the images of `vnd` disks on another file
   system until this is fixed.
2. devfs adds the nodes of new partitions only at a lookup of their names
   (`ls /dev/vnd0s1`). A read of the directory `/dev` does not find them,
   thus `lsblk` does not show them until a lookup.
3. The file systems do not empty the write cache of a disk: `sync(2)`,
   `fsync(2)` and a shutdown write the data to the disk, but do not send a
   flush command. If the power goes off, a disk with a write cache can lose
   the last writes. `diskctl DEVICE flush` empties the cache.

## Open items of SMP

These issues occur with four CPUs (`mxh up --cpus 4`). With two CPUs the
checks pass.

1. Subtest 1 of `test79` (JOB_FORK) gets `EINTR` from `wait(2)` and stops
   after too many errors. Then the test does not end. The cause is not
   known.

## Hardware crypto acceleration

OpenSSL selects its code for each CPU at run time (`OPENSSL_ia32cap`). The
AES-NI, PCLMULQDQ and SHA instructions use the SSE registers. The kernel
saves these registers with `fxsave`, thus OpenSSL can use these
instructions now. These parts are not complete:

1. The kernel does not use `xsave` and does not set `CR4.OSXSAVE`. Thus
   the AVX, AVX2 and AVX-512 registers are not saved on a context switch,
   and OpenSSL does not use its AVX code (for example AES-GCM with VAES,
   ChaCha20 and Poly1305 with AVX2, RSA with AVX-512 IFMA). The kernel must
   enable the state components in `XCR0` and save the state of each
   process with `xsave` or `xsaveopt`. The size of the save area comes from
   `cpuid` leaf 0xd, thus the area cannot be in the fixed `mcontext_t`.
2. The random number driver does not use `RDRAND` or `RDSEED` as an
   entropy source.
3. There is no `/dev/crypto` (cryptodev) for crypto devices, for example
   Intel QAT, or the crypto engines of ARM computers.
4. A harness check must show which code OpenSSL uses on a node
   (`openssl speed -evp aes-128-gcm`, `OPENSSL_ia32cap`).

## Notes

* SMP without the big kernel lock: each run queue and each process gets a
  lock, and each CPU keeps its own timers. Then IPC between two processes
  locks only these two processes, and the CPUs do not wait for each other.
  The work starts after the SMP port of amd64.
* SMP accounting: the clock tick bills the time of a server to the last
  billable process on the same CPU (`bill_ptr`). When the server works for
  a process on a different CPU, the system time and the `ITIMER_PROF` time
  of that process do not include the work of the server. The bill must
  follow the request, as the priority donation of D14 does.
* Open issue: when RS kills a driver that shares an IRQ line, the kernel
  keeps the line masked until the new driver enables it. To start the new
  driver, RS calls VFS, and VFS can need the disk. If the disk is on the
  same line, the node stops.
* Open issue: while one user process has all the user memory, each other
  user process that needs a new page gets SIGSEGV. VM has no way to make a
  process wait for memory or to stop the process that uses the most memory.
* Open issue: when a process forks while user memory is exhausted, VM panics
  with "do_fork: handle_memory for child failed". If `do_fork()` ignores
  that error, the memory of VFS changes later (its grant table gets bytes
  of text) and the posix tests stop. Thus a page stays in use after VM
  frees it. A process that uses the last user pages and then forks shows
  the issue.
* Open issue: one time, after the `memreserve` check, a `cat` process ran
  without end in the initialization of `malloc(3)`, because
  `sysconf(_SC_PAGESIZE)` gave 0. The `sysctl(2)` call to MIB must give the
  page size or an error. The cause is not known; the issue did not occur
  again.
* Open issue on SMP: in approximately one of six runs of the `regress`
  suite, the check of `arc4random(3)` after `fork(2)` fails: the parent and
  the child give the same numbers. The check does not fail when it runs
  alone. On a failure, the check shows the result of a read of
  `/dev/urandom` in the parent and in the child.
* Open issue on SMP (amd64, KVM): one time, the boot stopped because MFS
  waited for `virtio_blk`. The virtio queue had one completion that the
  driver did not take. In the capture
  (`.mxh/captures/20261217-161509-node13`), CPU 0 is in `hlt` with
  interrupts enabled, and the vector of IRQ 11 (0x5b, level) is in the
  IRR of its local APIC, but not in the ISR. The I/O APIC waits for the EOI
  (remote IRR 1). A CPU in this state must take the interrupt.
  The issue occurred a second time in approximately 100 boots
  (`.mxh/captures/20261219-013303-node2`), with the same state: vector 91
  in the IRR of CPU 0, TPR and PPR 0, CPU 0 in `hlt` with `IF` set. The
  one-shot timer of the local APIC of CPU 0 also did not wake the CPU in
  180 s. `mxh revive` of the capture, then `cont`: the CPU takes the
  interrupt at once, and the boot continues to the login prompt. Thus the
  state of the guest is correct, and the halted virtual CPU did not get
  its wake-up in the host (KVM or QEMU).
* VFS keeps the kqueues (`minix/servers/vfs/event.c`). Each kqueue has a
  slot in the `select` table, so the replies of the drivers and the pipe
  code reach it. `epoll` can use the same code.
* A Linux driver domain needs a hypervisor in MINIX-CS. The hypervisor must
  map a PCI device into the virtual machine through the IOMMU, so that the
  device cannot write to memory outside the virtual machine.
* A GPU in a Linux virtual machine does not give KMS to MINIX-CS directly.
  The display server must send frames to the virtual machine, or the
  virtual machine must share its scan-out buffers.
