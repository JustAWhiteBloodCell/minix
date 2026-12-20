# Services with threads: design

This document tells which system services have threads, and how services
with a high load (i915, VFS, VM) can handle requests on all CPUs at the
same time.

## Terms

* **Leader:** the first slot of a service. Its endpoint is the endpoint of
  the service.
* **Thread:** a slot of a service that shares the address space of the
  leader (see "Threads of system services" in `kernel-threads.md`).
* **Pool:** the threads of a service that receive requests for the
  endpoint of the leader.
* **Hand-off:** a request goes from the thread that receives it to a
  different thread that does the work.

## The threads of each service

| Service | Model | Who receives | Workers | Parallel |
|---|---|---|---|---|
| i915 (`libfbsdkpi`, `liblinuxkpi`, `libdrmkpi`) | Kernel threads (libpthread) | Pool workers (`CDEV_POOL_WORKERS`, 4) receive read, write and ioctl, run them and reply; the leader receives the other requests and gives them to a worker (condition variable) | Pool workers, `CDEV_WORKERS` (4), task queues (`mp_ncpus`, at least 4), callouts, interrupt threads | Yes |
| VFS | libmthread (cooperative) | The main thread; it gives each request to a worker (`worker_start()`) | `NR_WTHREADS` (9) | No: one thread runs at a time |
| ahci, nvme, virtio_blk (`libblockdriver`, `driver_mt.c`) | libmthread | The master thread; it puts requests in a queue for the workers | One for each device and queue (`MAX_WORKERS` 32; nvme 8; virtio_blk 4) | No |
| hdaudio (`libnbkpi`) | libmthread | The main thread; it gives each request to a worker | One for each request in progress | No |
| usbd, usb_hub, usb_storage (DDEkit) | DDEkit threads (contexts) | The DDEkit main loop | Not fixed | No |
| PM, VM, RS, DS, SCHED, IPC, MIB, IS | One thread | The process | None | No |
| All file systems (MFS, ext2, ISOFS, PFS, procfs, ptyfs, SHMFS, virtiofs, and others) | One thread (`libfsdriver`) | The process | None | No |
| UDS, LWIP (`libsockdriver`) | One thread | The process | None | No |
| All other drivers (tty, pty, network, audio, input, pci, acpi, xhci, and others) | One thread (`libchardriver`, `libblockdriver`, `libnetdriver`) | The process | None | No |

Only i915 has threads that run in parallel. VFS and the block drivers have
threads only to wait for more than one request at a time.

## Problem

* The kernel gives a message for a service to one slot: the leader
  (`mini_send()` and `mini_receive()` in `proc.c`). A thread cannot receive
  a request of the service. Thus each request of i915 costs two hand-offs:
  leader to worker, and worker to leader.
* A caller accepts a reply only from the endpoint that it called. Thus a
  worker cannot reply; the leader replies for it.
* SCHED puts a system service on the boot CPU, or on the CPU of its
  configuration (`cpu`). The clients of the service follow it to that CPU
  (`follow_server()` in `proc.c`).

## Design

### Receive for the service

* A thread of a service joins the pool with the kernel call
  `SYS_POOL` (`sys_pool_join()`). A thread in the pool can receive the
  requests that are sent to the leader.
* A thread of the pool receives with `RECEIVE` from `ANY` and the flag
  `IPC_POOL`. The kernel then looks for a message in the caller queue of
  the leader first, and then in the caller queue of the thread.
* `mini_send()` to the leader: if the leader does not wait in `RECEIVE`, the
  kernel gives the message to a thread of the pool that waits. It selects
  the thread on the CPU of the sender, if there is one; else the thread
  that waited the longest. If no thread waits, the message waits in the
  caller queue of the leader, as before.
* The same applies to asynchronous messages (`SENDA`): VFS sends its
  requests to drivers and file systems with `SENDA`. A thread of the pool
  that receives also takes the pending asynchronous messages of the
  leader, and `SENDA` to the leader gives the message to a thread of the
  pool that waits.
* Notifications and kernel signals go to the leader only. The leader does
  the interrupts and the system events.
* The thread gets the message with `m_source` set to the sender, as usual.
  The status of the receive tells that the message came for the leader.

### Reply for the service

* A thread of the pool can send as the leader: the `SEND`, `SENDNB` and
  `REPLYREC` calls with the flag `IPC_POOL`. The kernel sets the source of
  the message to the endpoint of the leader. A caller that waits for a
  reply from the leader thus accepts it.
* The kernel accepts the flag only from a thread in the pool of a service
  (`SYS_PROC` and the same page table as the leader).
* The thread that receives a request does the work and sends the reply. No
  hand-off is necessary.

### CPU of the threads

* SCHED schedules a thread of a service as a user process: the parent of
  the thread is the leader, not RS (`is_system_proc()`). Thus each thread
  goes to the CPU with the fewest user processes (`pick_cpu()`), and the
  threads of a pool go to different CPUs. The leader stays on the boot
  CPU or on the CPU of its configuration.
* The kernel gives a request to the pool thread on the CPU of the sender,
  if one waits (`pool_pick()`).
* A client that waits for a reply follows the thread that does the work:
  `follow_server()` takes the slot that gets the donation of the client,
  not the leader.

### Locks in the services

The threads of the pool run at the same time on different CPUs. The state
of a service that more than one thread can change must have a lock.

* **i915:** the shim has locks for its state. The state of
  `host_cdev.c` that only the leader uses (`busy`, `sels`) gets a mutex.
  `libchardriver` gets a function that handles one request without the
  global state of the library (`chardriver_process_mt()`).
* **VFS:** the workers become kernel threads. The locks of VFS (the
  three-level locks of vnodes and mount points, the locks of `fproc` and
  of `filp`) protect the objects, but the code also uses the fact that only
  one thread runs at a time. All global state gets a lock or a per-thread
  copy: the worker table, the count of pending requests, the select table,
  the timers, and the scratch buffers. The file systems stay with one
  thread: VFS can send a request to a file system from more than one thread
  at a time, and the requests wait in the queue of the file system.
* **VM:** page faults and memory calls of different processes can run at
  the same time. Each `vmproc` gets a lock; the physical page allocator,
  the region and memory object tables, and the page table code get locks.
  VM is the last step, because a lock error in VM can stop all processes.

### The receive pool of the shim

`host_cdev.c` of `libfbsdkpi` starts `CDEV_POOL_WORKERS` pool workers
(`fbsdkpi_cdev_pool_start()`) when the kernel has the pool.

* A pool worker receives with `POOLRECV`. It runs a read, a write or an
  ioctl of VFS itself, and replies with `POOLSENDNB`.
* If VFS does not wait for the reply (`ENOTREADY`), the reply goes on the
  done queue, and the leader sends it with `SENDA`.
* A pool worker gives all other messages to the leader through a mailbox
  (open, close, select, cancel, the requests of VM, notifications). These
  requests change the state of `libchardriver` and of the selects, which
  only the leader uses.
* The list of busy requests has a lock (`busy_lock`): a pool worker adds
  its request, and a cancel of the leader finds it.

## Live update and restart

RS cannot do a live update of a service that has threads (see
`kernel-threads.md`). It restarts such a service. A service with a pool
uses this rule.

## Stages

| Stage | Content | Test |
|---|---|---|
| 1 | Kernel: `SYS_POOL`, receive and send with `IPC_POOL`, choice of the thread on the CPU of the sender. | A test service with a pool of 2 threads: each request goes to a thread of the pool, a reply from a thread comes from the leader, and a request from a client on CPU N goes to the thread on CPU N. |
| 2 | The pool threads on different CPUs (SCHED does this); a client follows the thread that does its work. | Two clients on two CPUs: a thread on the CPU of each client does its requests. |
| 3 | i915 and the shim: the cdev workers receive and reply. | `drmtest_drv`: no hand-off for each ioctl; two clients on two CPUs do ioctls at the same time. |
| 4 | VFS: kernel threads for the workers, locks for the global state. | All suites pass; reads of two processes on two CPUs run at the same time. |
| 5 | VM: locks, page faults on all CPUs. | All suites pass; page faults of two processes on two CPUs run at the same time. |
