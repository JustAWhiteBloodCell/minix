# MINIX-CS roadmap

MINIX-CS is the name of this MINIX 3 spin.

## North star

1. Debian/MINIX-CS: a Debian distribution that runs on the MINIX-CS
   kernel and servers, as Debian GNU/Hurd does on the Hurd.
2. Linux driver domains: MINIX-CS runs Linux in a virtual machine and gives
   the virtual machine some PCI devices, for example a wireless network
   adapter or a GPU. A MINIX-CS server shows the function of the device to
   MINIX-CS programs, for example as a network interface or as a display.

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
| SMP without the big kernel lock | Not started; after the SMP port of amd64 | Kernel calls and IPC on all CPUs at the same time |
| Direct switch and IPC fast path (`amd64.md`, D12) | Done: reply-wait call and no implicit FPU in services (calls to PM 15 % and to VFS 42 % faster); a direct switch gives no gain (measured) | Fast IPC for all servers |
| Concurrent calls to PM (`amd64.md`, D13) | Design done | No short call waits behind fork or exec |
| Priority donation (`amd64.md`, D14) | Done | A responsive desktop under load |
| DTrace (`dtrace.md`) | Design done | Tracing on running nodes, harness checks, flight recorder in captures, performance work |
| Memory objects of VM, SHMFS, `shm_open`, `memfd_create`, `CDEV_MMAP` | Done (dma-buf descriptors open) | Graphics, Wayland, Qt, zero-copy IPC |
| DRM and graphics (`drm.md`) | Design done | LXQt with acceleration, Wayland |
| Device model and FreeBSD driver shim (`device-model.md`) | In work: registry events and PCI tree done | i915 and HDA on the ThinkPad T480 |
| Sound: NetBSD HD Audio and `audio(4)` (`audio.md`) | In work: play, record, mixing and select work in QEMU (steps 1-3); the T480 (step 4) next | Sound on the T480 and in QEMU |
| Items of `lxqt-port-gaps.md` | Open: items 1 to 5 and 7 done | LXQt |
| `kqueue` | Done (open items below) | LXQt (GLib, libevent), Debian |
| Job control: process groups in sessions, the foreground process group of a terminal | In work: `setpgid`, `tcsetpgrp`, Ctrl+C, Ctrl+Z and stop signals work (open items below) | ksh, bash, Debian |
| `epoll`, on top of `kqueue` | Not started | Linux programs, Debian |
| A C library and toolchain that Debian can use | Not started | Debian |
| Hardware virtualization (VT-x, AMD-V) and IOMMU (VT-d, AMD-Vi) | Not started | Linux driver domains |
| Servers that use devices in a Linux virtual machine | Not started | Linux driver domains |

## Open items of kernel threads

Kernel threads are a base for most later items. These parts are not
complete:

1. `exec` in a process with threads: end the other threads first.
2. The working directory, the root directory and the umask for all
   threads of a process, not for each thread.
3. Calls that threads cannot do yet: `wait4`, `ptrace`, the calls that set
   IDs, and `setsid`.
4. SMP: a change of the page table must apply to all CPUs that run a thread
   of the process.
5. A signal for the process goes to the leader, or to a thread that waits
   for it in `sigwait`. It must also go to a thread that does not block the
   signal, if the leader blocks it.
6. `_lwp_suspend` and `_lwp_continue`.
7. `dlclose` of a shared object that has registered `thread_local`
   destructors is not detected. rtld needs a reference count for each
   object (`__dl_cxa_refcount`).

libpthread is the NetBSD code without changes for MINIX.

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
while it was stopped go to it. The terminal stop signals do nothing to a
process of an orphaned process group. sh and ksh use job control:
Ctrl+Z, `jobs`, `bg` and `fg` work. Without a foreground group (no shell
with job control), Ctrl+Z does nothing.

A process in the background that reads its controlling terminal gets
`SIGTTIN`; with `TOSTOP`, a process that writes it gets `SIGTTOU` (PM call
`srv_job_access()`). If the signal stops the process, the terminal driver
keeps the read or write until the group of the process is the foreground
group. These parts are not complete:

1. A read or write that a stop signal stopped waits until its group is
   the foreground group. After `bg`, the job does not stop again with
   `SIGTTIN`: it waits in the read.
2. A process in the background that changes the terminal settings
   (`tcsetattr(3)`) does not get `SIGTTOU`.
3. `wait4(2)` does not report a continue: the headers do not have
   `WCONTINUED`.
4. A debugger that continues a slot with `ptrace(2)` also continues it
   when a stop signal stopped the process.
5. `setpgid(2)` on a child that has done `exec` does not give `EACCES`.
6. The `kern.proc` sysctl of MIB gives the group of the process as the
   foreground group of its terminal (`p_tpgid`).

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
  (remote IRR 1). A CPU in this state must take the interrupt, thus the
  cause can be in the host or in the moment of the capture. The issue did
  not occur again.
* VFS keeps the kqueues (`minix/servers/vfs/event.c`). Each kqueue has a
  slot in the `select` table, so the replies of the drivers and the pipe
  code reach it. `epoll` can use the same code.
* A Linux driver domain needs a hypervisor in MINIX-CS. The hypervisor must
  map a PCI device into the virtual machine through the IOMMU, so that the
  device cannot write to memory outside the virtual machine.
* A GPU in a Linux virtual machine does not give KMS to MINIX-CS directly.
  The display server must send frames to the virtual machine, or the
  virtual machine must share its scan-out buffers.
