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
| ufs (`libfbsdvfs`, `ufs.md`) | Kernel threads (libpthread) | Pool threads (`POOL_THREADS`, 17) receive the requests of VFS, run them and reply; the leader does the mount, the unmount and the other messages | Pool threads, 4 disk threads, the threads of the buffer cache | Yes |
| VFS | amd64: kernel threads (`threads.c`, made by PM, they wait with park and unpark); other architectures: libmthread | The main thread; it gives each request to a worker (`worker_start()`) | `NR_WTHREADS` (16); 8 of them only for the calls of services, because a process that waits for a file system or a driver keeps its worker (`worker.c`) | Calls on open files, `open` without `O_CREAT`, `stat` and `access`: yes. Other calls: no, they need the VFS lock in exclusive mode (`lock-removal.md`, section 2.1) |
| ahci, nvme, virtio_blk (`libblockdriver`, `driver_mt.c`) | libmthread | The master thread; it puts requests in a queue for the workers | One for each device and queue (`MAX_WORKERS` 32; nvme 8; virtio_blk 4) | No |
| hdaudio (`libnbkpi`) | libmthread | The main thread; it gives each request to a worker | One for each request in progress | No |
| usbd, usb_hub, usb_storage (DDEkit) | DDEkit threads (contexts) | The DDEkit main loop | Not fixed | No |
| PM, VM, RS, DS, SCHED, IPC, MIB, IS | One thread | The process | None | No |
| MFS (`libfsdriver`, `pool.c`) | amd64: kernel threads (`thread.c` of `libfsdriver`); the MFS of the boot image has one thread | Pool threads (`NR_THREADS`, 8) receive the requests of VFS, run them and reply; the leader does the mount, the unmount, the change of the driver and the other messages | Pool threads | Reads, `stat`, lookups and putnodes of data in memory: yes. Other requests: no, they need the lock of MFS in exclusive mode (`parallel.c`) |
| All other file systems (ext2, ISOFS, PFS, procfs, ptyfs, SHMFS, virtiofs, and others) | One thread (`libfsdriver`) | The process | None | No |
| UDS, LWIP (`libsockdriver`) | One thread | The process | None | No |
| All other drivers (tty, pty, network, audio, input, pci, acpi, xhci, and others) | One thread (`libchardriver`, `libblockdriver`, `libnetdriver`) | The process | None | No |

Only i915, ufs, VFS and MFS have threads that run in parallel. The block drivers have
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
  the thread is the leader, not RS (`is_system_proc()`). Each thread goes to
  a CPU that has the fewest threads of the same service, and of these to the
  one with the fewest user processes (`pick_cpu()`). Thus the threads of a
  pool go to different CPUs. The leader stays on the boot CPU or on the CPU of
  its configuration.
* The kernel gives a request to the pool thread on the CPU of the sender,
  if one waits (`pool_pick()`).
* A request that VFS sends for a process goes to the pool thread on the
  home CPU of that process: VFS puts the slot of the process in the flags
  of the asynchronous message (`AMF_FOR()`, in `cdev_io()`). Without this
  hint, the driver does the work of all processes on the CPU of VFS.
* A client that waits for a reply follows the thread that does the work:
  `follow_server()` takes the slot that gets the donation of the client,
  not the leader.
* A ready user process or pool thread does not wait on a CPU that runs a
  process with a higher priority while a different CPU is idle: it goes to
  the idle CPU (idle push, `push_ready()`, `idle_push()` and `idle_steal()` in `proc.c`).
  For example, VM has one thread: during the fork of a large process it uses
  its CPU for milliseconds, and the PM thread with the call of a user process
  on that CPU would wait for all of that time. The kernel moves a process when
  it becomes ready (`enqueue()`) and when its CPU picks a different process
  (`switch_to_user()`). A CPU that becomes idle after these checks takes such a
  process itself (`idle_steal()`). The boot option `no_idle_push=1` disables this. The
  regress checks `pm_fork_block` and `sched_starve` fail without it.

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

### VFS: the work for parallel workers

These parts of VFS use the fact that only one worker runs at a time
(`minix/servers/vfs`). Each part must change before two workers can run
at the same time.

1. **Per-worker globals.** `fp`, `self` and `err_code` (`glo.h`) are
   per-worker only because `worker_suspend()` and `worker_resume()` save
   and restore them at each switch. They become thread-local variables.
2. **Wake-ups.** `worker_sleep()` and `worker_wake()` use a condition
   variable without a condition: a signal before the wait is lost. The
   three-level lock (`tll.c`) changes its fields without a lock. Both get
   a mutex and a condition that the waiter tests.
3. **Thread IDs.** VFS uses `w_tid` as a small number: the transaction ID
   of a file system request, `dmap_servicing`, and `worker_get()`. VFS
   keeps its own worker number.
4. **The mthread error codes.** `mutex_trylock()` gives `-EDEADLK` (the
   caller has the mutex) or `-EBUSY`. `filedes.c` and `read.c` use this;
   libpthread does not give `EDEADLK`. VFS records the owner of these
   mutexes.
5. **Replies.** The deferred reply is one slot (`reply_msg`,
   `reply_dest`, `reply_r` in `main.c`). `cdev.c` and `sdev.c` send a
   request before they record the worker that waits, so an early reply is
   lost. The table of `asynsend` (libsys) and the timers (libtimers) are
   shared by all threads.
6. **Tables.** VFS finds a free vnode, filp, select entry, file lock or
   kqueue entry and then takes it, without a lock in between. Reference
   counts (`filp_count`, `filp_selectors`, `v_ref_count`) and counters
   (`susp_count`, `reviving`, `sending`, `pending`, `busy`) change without
   a lock.
7. **The main thread.** The main thread does the work of PM (`fork`,
   `setuid`) and changes the `fproc` of a process while a worker can use
   it. The main thread also writes the fields of other workers when a
   driver or a file system stops.

8. **Threads of VFS.** PM makes a thread only after VFS knows it
   (`VFS_PM_THREAD`). VFS cannot answer while its only thread waits for
   PM: PM must start a thread of VFS without this request.
9. **The identity of VFS.** File systems, drivers, VM, PM and the kernel
   (`do_copy()`) accept some messages only from `VFS_PROC_NR`. A thread of
   VFS has its own endpoint. The kernel must send the messages of a VFS
   thread with the endpoint of VFS, and give a reply to the thread that
   waits for it.

The state on amd64: items 1, 3, 4, 8 and 9 are done.

* The workers are kernel threads (`threads.c`). VFS does not use
  libpthread, because the start of libpthread calls PM, and PM waits for
  VFS while the system starts. PM starts a thread of VFS at once.
* One lock (the VFS lock) keeps the cooperative behavior in its exclusive
  mode: a thread runs VFS code only while it has the lock, and releases it
  only when it waits. Items 2, 5, 6 and 7 thus stay correct. The calls on
  open files run in the shared mode of the lock, on all CPUs at the same time
  (`lock-removal.md`, section 2.1).
* Each thread has its own globals of item 1 (`thread_cur()` finds them from
  the address of the stack).
* VFS has the privilege flag `LEADER_IPC`. The kernel sends each message
  of a VFS thread with the endpoint of VFS, with the send mask of VFS, and
  gives a reply to the thread that waits for it (`ipc_proc()`,
  `rwait_add()`, `rwait_pick()` in `proc.c`). The alarm of a VFS thread
  is the alarm of VFS, because only the main thread receives
  notifications. A message that the kernel sends for a thread (a page
  fault, the end of a quantum) comes from the thread itself.
* The threads of VFS share the priority donations (`group_donations()` in
  `proc.c`). The donation of a caller goes to the thread that receives the
  request, but that thread can wait for the VFS lock while a different
  thread holds it. Thus VFS counts the donations to all its threads, and
  each thread runs with the highest priority of these donations, as one
  VFS process did. Without this, a service with a priority above VFS that
  keeps the CPU of VFS busy stops VFS (regress check `svc_vfsprio`).
* A worker sends its reply and receives its next request in one kernel
  call (`POOLREPLYREC`: `SENDNB`, then `POOLRECV`). Thus a call to VFS
  takes two kernel entries, as with one VFS process.

* The kernel gives each new thread of a system service the next CPU in
  turn (`thread_cpu()` in `do_fork.c`). Thus the workers of VFS wait on
  all CPUs, and the kernel gives a request to the worker on the CPU of
  the client.
* The VFS lock is a ticket lock (`lock_take()`, `lock_give()`). A thread
  that waits for it first spins on its CPU (`LOCK_SPINS`), then parks.
  There is no inner spin lock: the kernel does not preempt a thread of VFS
  for another thread of VFS with the same priority, thus a thread that
  spins for an inner lock can keep the CPU of the thread that holds it.
* VFS handles the messages in the order in which the kernel gave them.
  The workers receive on different CPUs: without an order, a worker with a
  later message can take the lock first. A driver can send two messages
  in a short time (for example the select reply for an earlier poll, and
  then the reply to a new select request), and their order is important.
  Thus the kernel gives a delivery number to each message from ANY that
  the leader or a thread of a `LEADER_IPC` service receives
  (`IPC_STATUS_SEQ()` in the IPC status), and a thread that received a
  message of a driver or a service takes its ticket in the order of these
  numbers (`msg_wait()`). A call of a user process in shared mode does not
  wait for the earlier messages: its caller waits for the reply, thus no
  earlier message can change the call. The later messages of drivers and
  services wait for it.
  A notification has no place in the order: it has no data, and only the
  leader receives it. If the later messages waited for a notification, they
  would wait until the CPU of the leader runs the leader, also when other
  CPUs are idle. A thread that waits for its turn keeps the order also when
  the thread with the earlier message waits some seconds for its CPU
  (`MSG_TURN_WAIT_S`; the regress check `vfs_late_thread`).
  A thread that waits for its turn spins only a short time, then parks:
  the thread with the earlier message can be on the same CPU, and it runs
  only when the CPU is free.
  SEF tells VFS about the messages that it handles itself
  (`sef_setcb_handled()`). The regress check `pty_poll_ready` shows the
  issue: without the order, approximately half of the polls of a
  pseudo-terminal with POLLIN had no data on 2 CPUs.

Measurements of stage 4, QEMU with KVM, 4 CPUs. N processes each do 50000
calls (`lseek(2)` touches only VFS; `fstat(2)` goes to MFS too):

| Calls | One VFS process | VFS kernel threads |
|---|---|---|
| `lseek`, 1 process | 0.065 s | 0.065 s |
| `lseek`, 4 processes | 0.717 s | 0.199 s |
| `fstat`, 1 process | 0.188 s | 0.210 s |
| `fstat`, 2 processes | 0.433 s | 0.800 s |
| `fstat`, 4 processes | 1.031 s | 1.090 s |

A call that only VFS does now runs on the CPU of the client. A call that
goes to a file system crosses to the CPU of the file system, which has one
thread: with two clients this costs more than one VFS process on the CPU
of MFS.

A parallel compile does not run faster: 8 compiles of a small program take
0.27 s with 1 job, and 32 compiles take 1.12 s with 4 jobs. The kernel
event trace (`mxh inspect --timeline`) shows the cause:

* The system services (VM, MFS, PM, PFS) have one thread each, on the
  boot CPU. A compile makes approximately 2000 page faults and 450
  `brk(2)` calls to VM, and many file system calls to MFS. With 4 jobs,
  the boot CPU is busy all the time, and CPUs 1 to 3 are approximately
  80 % idle: their processes wait for the boot CPU.
* IPC affinity (`follow_server()` in `proc.c`) moves a user process that
  calls a server to the CPU of the server, if no other user process is
  there. Thus one compiler at a time runs on the boot CPU, next to the
  services. Each CPU takes at most one such process (its guest), also
  when the guest waits for a reply. A guest that made no call for 2 ticks
  (for example a shell that waits for its command) gives its place to the
  next caller. The regress check `ipc_guest` shows both rules.
* Without IPC affinity (boot option `no_ipc_affinity=1`), the processes
  stay on CPUs 1 to 3, but each call to a service on the boot CPU costs
  two IPIs and the wake-up of a halted CPU: `fstat(2)` takes 20 us
  instead of 4 us. 1 job then takes 0.73 s, and 4 jobs still take 1.15 s.

The work for this:

1. Less work for each page fault in VM (done). For a fault that only adds
   a mapping, VM makes one kernel call: `pt_writemap()` stops the
   processes of the address space only when it changes an entry that is
   present (the check "VM makes one kernel call for a page fault that only
   adds a mapping" of the `dtrace` suite). A fault on new memory takes
   2.2 us.
2. Calls to a CPU without the IPI and the wake-up (done). A CPU that has
   no work polls for 50 us (boot option `idle_poll_us`) before it halts,
   and a CPU that gives work to a polling CPU does not send an IPI (the
   check "an idle CPU polls for work before it halts" of the `apic`
   suite). Without IPC affinity, a call to PM on a different CPU then
   causes 0.01 halts instead of 0.8, and 32 compiles with 4 jobs take
   1.04 s instead of 1.17 s. With IPC affinity they take 1.05 s instead of
   1.12 s: the services on the boot CPU are the limit.
3. Fewer VM exits for each call to a CPU (done). A CPU that finds work in
   its idle poll does not change its timer: it changes the timer only
   before it halts. A call to PM on a different CPU then causes 0.42 VM
   exits instead of 4.1, `getpid(2)` from CPU 1 takes 1.9 us instead of
   7.1 us, and `stat(2)` 21 us instead of 93 us.
4. VM, MFS and PM on more than one CPU (stage 5 of this document). The
   next limit is `exec(2)`: 4 processes that each do exec take 6 times as
   long as one process.

The order: 1 to 4 first (no change in behavior while the workers stay
cooperative), then 5 and 6 with a global lock that a worker releases only
at a blocking point, then smaller locks where a test shows contention.

## Measurements

QEMU with KVM, 4 CPUs. `ioloop` does `DRM_IOCTL_VERSION` through
`drmtest_drv` (a driver of the DRM shim). `spinloop` does an ioctl of
`cdev_drv` that does approximately 150 µs of work in the driver.

| Case | Before stages 1 to 3 | After stages 1 to 3 |
|---|---|---|
| One `DRM_IOCTL_VERSION` | 14.6 µs | 4.8 µs |

| Clients of `spinloop`, 3000 ioctls each | Without `AMF_FOR()` | With `AMF_FOR()` |
|---|---|---|
| 1 | 0.42 s | 0.45 s |
| 2 | 0.76 s | 0.51 s |
| 3 | 1.29 s | 0.71 s |

The time of `DRM_IOCTL_VERSION` with more than one client does not get
better: VFS on one CPU does the work of all clients. Stage 4 removes this
limit.

## Live update and restart

RS cannot do a live update of a service that has threads (see
`kernel-threads.md`). It restarts such a service. A service with a pool
uses this rule.

## Stages

| Stage | Content | Test |
|---|---|---|
| 1 | Kernel: the IPC calls `POOLRECV` and `POOLSENDNB`, choice of the thread on the CPU of the sender. | A test service with a pool of 2 threads: each request goes to a thread of the pool, a reply from a thread comes from the leader, and a request from a client on CPU N goes to the thread on CPU N. |
| 2 | The pool threads on different CPUs (SCHED does this); a client follows the thread that does its work. | Two clients on two CPUs: a thread on the CPU of each client does its requests. |
| 3 | i915 and the shim: the cdev workers receive and reply. | `drmtest_drv`: no hand-off for each ioctl; two clients on two CPUs do ioctls at the same time. |
| 4 | VFS: kernel threads for the workers, locks for the global state (see "VFS: the work for parallel workers"). | All suites pass; reads of two processes on two CPUs run at the same time. |
| 5 | VM: locks, page faults on all CPUs. | All suites pass; page faults of two processes on two CPUs run at the same time. |
