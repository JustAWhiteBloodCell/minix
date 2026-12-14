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
| Kernel threads (`kernel-threads.md`) | Open: stages 1 to 4 done, except libc++ threads | LXQt (Qt, GLib), Debian, all later items |
| amd64 port | Not started | Speed, Debian, VMs with large memory |
| Items of `lxqt-port-gaps.md` | Not started | LXQt |
| `kqueue` | Not started | LXQt (GLib, libevent), Debian |
| `epoll`, on top of `kqueue` | Not started | Linux programs, Debian |
| A C library and toolchain that Debian can use | Not started | Debian |
| Hardware virtualization (VT-x, AMD-V) and IOMMU (VT-d, AMD-Vi) | Not started | Linux driver domains |
| Servers that use devices in a Linux virtual machine | Not started | Linux driver domains |

## Open items of kernel threads

Kernel threads are a base for most later items. These parts are not
complete:

1. libc++ threads: `std::thread` and `std::mutex`. libc++ is built with
   `_LIBCPP_HAS_NO_THREADS` on MINIX.
2. `exec` in a process with threads: end the other threads first.
3. The working directory, the root directory and the umask for all
   threads of a process, not for each thread.
4. Calls that threads cannot do yet: `wait4`, `ptrace`, the calls that set
   IDs, and `setsid`.
5. SMP: a change of the page table must apply to all CPUs that run a thread
   of the process.
6. A signal for the process goes to the leader only. It must go to a
   thread that does not block the signal.
7. Cancellation does not interrupt a thread that waits in VFS, for example
   in `read` from a pipe. The thread sees the cancellation when the call
   ends.
8. Guard pages of thread stacks need `mprotect` in VM.
9. Process-shared and named semaphores, `sigwait`, `_lwp_suspend` and
   `_lwp_continue`.

## Notes

* `kqueue` and `epoll` need a VFS event queue for each process, and events
  from the drivers and the file servers. The `select` code of VFS is a
  start.
* A Linux driver domain needs a hypervisor in MINIX-CS. The hypervisor must
  map a PCI device into the virtual machine through the IOMMU, so that the
  device cannot write to memory outside the virtual machine.
* A GPU in a Linux virtual machine does not give KMS to MINIX-CS directly.
  The display server must send frames to the virtual machine, or the
  virtual machine must share its scan-out buffers.
