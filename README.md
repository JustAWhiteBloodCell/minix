# MINIX-CS

MINIX-CS is a spin of MINIX 3.4. It keeps the MINIX design: a small kernel,
and drivers and servers that are user processes. It adds the parts that a
current desktop and current software need: amd64, SMP, kernel threads,
modern memory management, a current compiler and fast IPC.

This document tells how the system works, what it can do and what is
measured. It uses ASD-STE100 Simplified Technical English.

## Goals

* **Near goal:** the LXQt desktop runs on MINIX-CS.
* **North star:** Debian/MINIX-CS, a Debian distribution on the MINIX-CS
  kernel and servers. Linux driver domains: a Linux virtual machine drives
  some PCI devices, and a MINIX-CS server gives their function to MINIX-CS
  programs.

`docs/roadmap.md` has all work items and their status.

## How the system works

### The kernel

The kernel does only the work that needs privileged mode: it schedules
processes, sends messages between processes, handles interrupts and
exceptions, and gives kernel calls to system processes. All other work is
in user processes.

Processes speak to each other with fixed-size messages. A program calls
`read(2)`: libc sends a message to VFS, and VFS sends messages to a file
system server and to a driver. A crash of a driver does not stop the
system: the reincarnation server (RS) starts a new copy of the driver.

### The servers

| Server | Function |
|---|---|
| PM | Processes and threads: `fork`, `exec`, `exit`, `wait`, signals, sessions and process groups, job control. |
| VFS | Files, sockets, pipes, `select`, `kqueue`. It sends file system calls to the file system servers and device calls to the drivers. |
| VM | Memory: page tables, `mmap`, `mprotect`, memory objects (shared memory, `memfd`). |
| RS | It starts, watches and restarts the drivers and servers. |
| MIB | `sysctl(2)`. |
| SCHED | The scheduling policy of user processes. |
| DS | A data store and the names of the services. |
| devman | The device tree, with the PCI functions and their drivers; `/dev/devctl` gives device events. |
| MFS, SHMFS, PFS, procfs, ptyfs, virtiofs, ext2, isofs | File systems: MINIX file system, memory files (`/dev/shm`), pipes, `/proc`, pseudo terminals, host directories, ext2, CD-ROM. |
| lwip, uds | TCP/IP, and UNIX domain sockets. |

### What MINIX-CS adds to the kernel

* **amd64.** The kernel, the servers and the userland run in 64-bit mode.
  Processes can use memory above 4 GB. i386 builds stay available.
* **SMP.** The kernel runs on up to 8 CPUs. One big kernel lock keeps
  the kernel data safe; the work under the lock is small.
* **Kernel threads.** A process can have more than one thread. Each
  thread has a kernel slot and its own TLS base. A blocking call in one
  thread does not stop the other threads. `libpthread` is the NetBSD code.
  See `docs/kernel-threads.md`.
* **Reply-wait IPC.** A server sends its reply and waits for the next
  request in one kernel call. The services do not use the FPU, so a
  switch to a service does not save FPU state.
* **Time page.** The kernel shares a read-only page with the time and the
  TSC data. `clock_gettime(2)` reads the time without a message to PM.
* **Priority donation.** A server that works for a caller runs at the
  priority of the caller. The time of the server counts against the
  caller. A busy low-priority process cannot make an interactive process
  wait.
* **Clock.** The x86 clock ticks 1000 times each second. An idle CPU does
  not take clock ticks (tickless idle).

### The userland

The userland comes from NetBSD: libc, the shells, the tools and most
libraries. The base system includes:

* GNU bash 5.2.37 (`/bin/bash`), with job control.
* Clang 13, LLVM 13 and libc++ 13, as the cross compiler and as the native
  compiler in the image. C++17 works.
* X11 (Xorg) on i386 and amd64.
* DTrace, with the `ipc` and `profile` providers, `stack()` and `ustack()`.
* NetBSD HD Audio and `audio(4)`: programs play and record sound.
* libffi 3.4.6.
* xcb-util 0.4 (util, image, keysyms, render-util, icccm, ewmh) for the
  XCB platform plugin of Qt 5.
* libxkbcommon 0.5.0 and libxkbcommon-x11.

## Features

| Area | Feature | Status |
|---|---|---|
| Architecture | amd64, i386 | Done |
| Architecture | SMP, up to 8 CPUs | Done (big kernel lock) |
| Architecture | Memory above 4 GB | Done |
| Processes | Kernel threads, `__thread`, `libpthread` (cancel, timed waits, mutex types) | Done |
| Processes | Job control: sessions, process groups, `tcsetpgrp`, Ctrl+C, Ctrl+Z, `SIGTTIN`, `SIGTTOU`, `WUNTRACED`, `WCONTINUED` | Done (open items in the roadmap) |
| Processes | `sigaltstack(2)` | Done |
| Memory | `mprotect(2)`, guard pages, text protection | Done |
| Memory | Shared anonymous memory across `fork` | Done |
| Memory | `shm_open`, `memfd_create`, `CDEV_MMAP` (memory objects of VM) | Done |
| Memory | Writable `MAP_SHARED` mappings of disk files | Not available |
| Events | `poll`, `select`, `kqueue` (read, write, timer, vnode, proc, signal) | Done |
| Events | `epoll` | Not started |
| IPC | POSIX message queues, SysV IPC, `SCM_RIGHTS`, `LOCAL_PEEREID` | Done |
| Locale | UTF-8 locales in dynamic programs | Done |
| Devices | virtio-blk, virtiofs, VMware SVGA, Bochs display (`/dev/fb0`) | Done |
| Devices | HD Audio | In QEMU; the ThinkPad T480 is next |
| Devices | Device tree and device events (devman) | Done |
| Tools | Clang 13 and libc++ 13, cross and native | Done |
| Tools | CMake cross builds for MINIX-CS | Done |
| Tools | DTrace | Done |
| Desktop | X11 | Done |
| Desktop | LXQt | In work (`docs/lxqt-port-gaps.md`) |

## Performance

All values come from measurements on QEMU with KVM. The commit message of
each change gives the method and the full data.

| Change | Before | After |
|---|---|---|
| Fewer local APIC accesses on each kernel exit and IPI (`4adbcfa27`) | 3.01 VM exits for each system call (1 CPU) | 0.01 |
| The same change, `mxh bench` on amd64 SMP with 2 CPUs: 500 `fork` and `exec` | 2.830 s | 1.204 s |
| The same change: create and delete 1000 files | 1.040 s | 0.628 s |
| The same change: write 64 MiB | 2.697 s | 0.596 s |
| The same change: read 64 MiB | 1.425 s | 0.270 s |
| The same change: compile a small C program | 0.649 s | 0.122 s |
| Time page (`8fcfc61e4`): `clock_gettime(2)` | about 3400 cycles | about 75 cycles (amd64) |
| Reply-wait IPC, no FPU in services (`fcf846a8b`): `getpid(2)` | 2970 cycles, 3 kernel entries | 2530 cycles, 2 kernel entries (-15 %) |
| The same change: `fcntl(2)` | 5630 cycles | 3290 cycles (-42 %) |
| The same change: the `posix` suite | 1492 s | 1352 s |
| Less work under the big kernel lock (`434d8c701`): cost of a call on 4 CPUs, compared with 1 CPU | 7.7 times | 1.8 to 2.0 times |
| Priority donation (`dfaaaebc9`, `1a4b35ae5`): longest `getpid(2)` of an interactive process while busy processes run | 400 to 800 ms | less than 0.1 ms |
| The same change: longest read of a small file under load | 401 to 597 ms | less than 0.1 ms |
| Clock at 1000 Hz (`9fb933088`): `nanosleep` of 1 ms | 33 ms | 2.2 ms |
| virtio-blk disks in the harness (`62fea120d`): write and sync 64 MiB | 270 s (IDE) | 0.45 s |
| devman events without polling (`59769ef35`): wakeups of `devmand` when there are no events | 20 each second | 0 |

## Quick start

The host needs Linux with KVM, Python 3.10 or later, QEMU and Podman. The
build runs in a container.

```bash
harness/bin/mxh build --arch amd64
```

```bash
harness/bin/mxh up --build latest-amd64 node2
```

```bash
harness/bin/mxh exec node2 -- uname -a
```

```bash
harness/bin/mxh check --build latest-amd64 --suites smoke,regress
```

`harness/README.md` describes all commands: builds (i386, amd64, SMP,
X11), nodes, shared directories, test suites, parallel checks,
benchmarks, captures of stuck nodes and the kernel event trace.

## Tests

The harness runs these suites on QEMU nodes:

| Suite | Contents |
|---|---|
| `smoke` | The agent, the compiler, file transfer, input and the framebuffer. |
| `regress` | One check for each issue that was found and fixed. Each check shows the root cause. |
| `threads` | TLS and thread checks. |
| `posix` | The MINIX POSIX test programs. |
| `dtrace` | DTrace checks. |
| `apic` | Local APIC, I/O APIC, clock and VM exit checks. |
| `bash` | Bash language features that need system support, and an interactive shell on a terminal. |
| `libs` | libffi, xcb-util and libxkbcommon checks. |
| `cmake` | A CMake project, cross-built and run on the node. |
| `kyua` | The NetBSD ATF tests. |

`mxh check` runs suites in parallel, each on a new node.

## Source tree

| Directory | Contents |
|---|---|
| `minix/kernel` | The kernel. |
| `minix/servers` | PM, VFS, VM, RS, MIB, SCHED, DS, devman and the other servers. |
| `minix/drivers` | The drivers. |
| `minix/net` | The network services (lwip, uds). |
| `minix/fs` | The file system servers. |
| `minix/lib` | The libraries of the system services, and the MINIX parts of libc. |
| `lib`, `bin`, `usr.bin`, `sbin`, `usr.sbin` | The NetBSD userland. |
| `external` | Third-party software: LLVM (`external/apache2/llvm`), bash (`external/gpl3/bash`), libffi and others. |
| `harness` | The development harness (`mxh`) and the guest test programs. |
| `docs` | Designs, the roadmap and the gap surveys. |

## Documents

| Document | Contents |
|---|---|
| `docs/roadmap.md` | Goals, work items, open items and open issues. |
| `docs/amd64.md` | The amd64 port and the performance decisions D10 to D14. |
| `docs/kernel-threads.md` | Kernel threads. |
| `docs/llvm.md` | Clang, LLVM and libc++ 13. |
| `docs/dtrace.md` | DTrace. |
| `docs/device-model.md` | The device model and the FreeBSD driver shim. |
| `docs/drm.md` | DRM and graphics. |
| `docs/audio.md` | Sound. |
| `docs/lxqt-port-gaps.md` | What LXQt needs and what is missing. |
| `harness/README.md` | The harness. |
| `AGENTS.md` | Rules for agents that work in this repository. |

## License

MINIX 3 uses the BSD license; see `LICENSE`. Third-party software in
`external` and `gnu` has its own license.
