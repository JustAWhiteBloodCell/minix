# Kernel threads: design

This document describes how MINIX supplies kernel threads. Each thread is a
process slot. All threads of a process share one address space and one
file descriptor table. PM shows the threads as one process with one PID.

For the reasons, see `lxqt-port-gaps.md`.

## Terms

| Term | Meaning |
|---|---|
| Slot | An entry in the process tables of the kernel, PM, VM, VFS and SCHED. A slot has one endpoint. |
| Thread | A slot that shares its address space with other slots. |
| Leader | The first thread of a process. The leader slot owns the shared state. |
| Group | The leader and all the threads that share its address space. |
| Thread ID | The endpoint of the slot of a thread. |

## Rules

1. Each thread has its own slot, endpoint, registers, FPU state, TLS base,
   signal mask and scheduling state.
2. All threads of a group share the address space, the file descriptor
   table, the working and root directories, the umask, the PID, the user
   and group IDs, and the signal actions.
3. The leader slot stays in use until all other threads of the group have
   exited. If the leader thread calls `pthread_exit` before the other
   threads, the leader thread waits. It does not release the slot.
4. A call to `exit` from any thread ends the whole group.
5. A call to `fork` from a thread makes a child with one thread. The child
   gets a copy of the address space and the file descriptor table.
6. The first version does not support `exec` in a group with more than one
   thread. `exec` from a thread fails with `ENOTSUP`. `exec` from a leader
   that has threads fails with `EBUSY`.
7. The first version supports uniprocessor kernels only. See "SMP".

## Kernel

### TLS base

The kernel keeps a TLS base for each slot, `p_seg.p_tls_base`.

* The GDT has one TLS descriptor for each CPU (`TLS_INDEX(cpu)`). The
  descriptor is a user data segment with a limit of 4 GiB.
* Before the kernel returns to a user process, the kernel writes the TLS
  base of the process into the descriptor of the CPU. Then it loads `%gs`
  with the TLS selector. The kernel does this on all three return paths
  (`int`, `sysenter`, `syscall`).
* A process with a TLS base of 0 sees the same memory through `%gs` as
  through `%ds`.
* `sys_fork` copies the TLS base. `sys_exec` sets it to 0.
* A new kernel call, `SYS_SETTLS`, sets the TLS base of a slot. Only PM
  can use it.

libc uses TLS variant II, as on NetBSD i386. `%gs:0` holds a pointer to the
thread control block.

### Address space switch

`__switch_address_space` sets `ptproc` to the next process at each switch.
It does this also when the next process has the same `%cr3`. Thus `ptproc`
is never a thread slot that the kernel has already cleared.

### Thread start

The kernel needs no new call to start a thread. PM and VM use the existing
calls:

1. VM calls `sys_fork` to copy the slot of the calling thread to the new
   slot.
2. VM binds the new slot to the page table of the leader (`pt_bind`).
3. PM calls `sys_exec` with the entry point and the stack pointer.
   `_lwp_makecontext` puts the argument of the thread function on the stack.
4. PM calls `SYS_SETTLS` with the TLS base of the new thread.
5. PM starts scheduling for the new slot.

## VM

* A thread slot has its own `vmproc` entry. The entry has the flag
  `VMF_THREAD` and the slot number of the leader in `vm_leader`.
* `vm_space(vmp)` gives the `vmproc` of the leader for a thread, and `vmp`
  for all other entries. All code that uses the regions or the page table
  uses `vm_space`. This includes page faults, `mmap`, `munmap`, `brk`,
  `fork` and the memory requests from VFS.
* Replies, `sys_kill` and `VMCTL_CLEAR_PAGEFAULT` use the endpoint of the
  calling slot, not the endpoint of the leader.
* A new request, `VM_THREAD`, makes a thread slot. VM calls `sys_fork`
  without a copy of the address space, then binds the new slot to the page
  table of the leader.
* `VM_EXIT` for a thread slot clears the slot only. The address space stays
  until the leader exits.
* The sanity checks skip thread slots, because the leader owns the regions.

## PM

* A thread slot has its own `mproc` entry, with the flag `THREAD` and the
  leader slot in `mp_leader`. `mp_pid` and the user and group IDs are the
  same as those of the leader. `mp_parent` of a thread is the leader slot.
  `getppid` gives the parent of the leader.
* `mp_sigact` of a thread points to the signal actions of the leader.
  `mp_catch` and `mp_ignore` of the leader apply to all threads. The signal
  mask is per thread.
* The reply to `fork` and `PM_THREAD_CREATE` goes to the slot in
  `mp_creator`. A child of `fork` from a thread has the leader as parent.
* `sigaction` and `setitimer` from a thread change the state of the leader.
  `exec`, `ptrace`, the calls that set IDs, and `setsid` from a thread fail
  with `ENOTSUP`.
* Any thread can call `wait4`. The children belong to the leader. The
  thread waits in its own slot; an exiting child wakes the first slot of
  the process that waits for it.
* Each thread slot has its own alternate signal stack (`sigaltstack`). A
  new thread has none; a child of `fork` gets the stack of the thread that
  calls `fork`.
* New calls:

  | Call | Effect |
  |---|---|
  | `PM_THREAD_CREATE` | Makes a thread. The arguments are the entry point, the stack pointer and the TLS base. The reply is the endpoint of the thread, which is also the thread ID. |
  | `PM_THREAD_EXIT` | Ends the calling thread. For the leader, this waits until the other threads exit. |
  | `PM_SETTLS` | Sets the TLS base of the calling thread. |
  | `PM_THREAD_KILL` | Sends a signal to one thread of the group of the caller. |
  | `PM_THREAD_PARK` | Stops the calling thread until an unpark, a signal or a time-out. It can first unpark one other thread. If an unpark came before the park, the call returns `EALREADY` at once. |
  | `PM_THREAD_UNPARK` | Unparks one thread or an array of threads. With a flag, it interrupts the call of the thread with `EINTR` (`_lwp_wakeup`). |
  | `PM_THREAD_SELF` | Gives the thread ID of the caller. |
  | `PM_THREAD_NAME` | Sets or gets the name of a thread. |
  | `PM_SCHED_YIELD` | Gives the CPU to the next process of the same priority. |
  | `PM_SIGTIMEDWAIT` | Waits until a signal in a set is pending for the thread or its process, and accepts the signal. A wake-up (`_lwp_wakeup`) interrupts the wait. |

* PM keeps the park state in the flags `PARKED` and `UNPARKED` of the
  slot. The time-out of a park uses the timer `mp_park_timer`. `exit` and
  a signal stop this timer. libc does not use `PM_THREAD_PARK` and the
  unpark without a flag: the kernel parks the threads (see "Park in the
  kernel"). PM keeps the calls for programs that were linked before.

* PM sends a signal for the process to the leader slot. A fatal signal ends
  the whole group.
* `exit` and a fatal signal end the group in this order: stop the leader
  and all threads, end each thread slot, then end the leader as usual. A
  slot that waits for VFS ends after the VFS reply.
* `kill` and the process list use the leader slot only.

## VFS

* A thread slot has its own `fproc` entry. The entry holds the per-thread
  state: the blocked call, the worker and the message.
* Each slot has a file descriptor table in `fdtable`, with the
  close-on-exec set. `fp_fdt` of a slot points to its own table. `fp_fdt`
  of a thread points to the table of its leader.
* Each table has a lock. VFS does one call at a time on a table, so two
  threads cannot get the same new file descriptor. A call that suspends,
  for example a `read` from a pipe, releases the lock.
* A new request from PM, `VFS_PM_THREAD`, makes the `fproc` entry of a
  thread. The entry gets a copy of the working and root directories and of
  the umask of the leader. In the first version, `chdir`, `chroot` and
  `umask` change only the calling thread.
* `VFS_PM_EXIT` for a thread slot does not close the file descriptors.
* `pselect` and `pollts`: PM counts the caught signals that interrupt
  the calls of each slot (`mp_sigcount`), and sends the count with each
  `VFS_PM_UNPAUSE`. `sigprocmask` gives the count from before it delivers
  the signals that the new mask lets through. libc sets the mask of the
  call, and gives the count to `select`. VFS returns `EINTR` at once if
  the count changed, so no signal can come in the gap before the call
  waits. Then libc sets the old mask again.

## SCHED

PM starts scheduling for a thread with the leader as the parent. Thus the
thread gets the priority and the quantum of the leader.

## libc and libpthread

* `lib/libc/tls` and the TLS code of `ld.elf_so` are enabled on MINIX.
  `_lwp_setprivate` sends `PM_SETTLS`.
* `exec` puts `AT_STACKBASE`, the top of the main stack, in the aux
  vector. `getrlimit(RLIMIT_STACK)` gives the size of that stack.
* `libpthread` is the NetBSD library. It uses the `_lwp_*` calls of libc,
  which send the PM calls above. Mutexes and condition variables keep a
  wait queue in the library and park in PM until a wake-up.
* The kernel keeps an `lwpctl` structure for each process slot, in the
  read-only kernel information page (`kuserinfo.kui_lwpctl`). At each
  context switch, it writes the CPU of the thread that starts to run, and
  `LWPCTL_CPU_NONE` for the thread that stops. `_lwp_ctl` gives the
  structure of the calling thread. A thread that waits for a lock spins
  only while the owner of the lock runs on a CPU; otherwise it parks.
* libc is built with `_REENTRANT`. `errno` is per thread, and `malloc`,
  stdio, `gdtoa` and `arc4random` use locks when the process has more than
  one thread. `fork` runs the `pthread_atfork` handlers.
* `ld.elf_so` locks its state with `_lwp_park` and `_lwp_unpark`, so
  threads can allocate TLS, call `dlopen` and resolve symbols at the same
  time.
* libc supplies `__cxa_thread_atexit`. `pthread_exit` and `exit` call the
  destructors of the C++ `thread_local` objects of the thread. libc++ is
  built with thread support: `std::thread`, `std::mutex` and the other
  thread classes need `-pthread`.
* The IPC server keeps the POSIX semaphores (the `_ksem_*` calls of libc),
  so processes can share them: unnamed semaphores with `pshared`, and named
  semaphores (`sem_open`). A thread that waits blocks in the IPC server.
  When a process ends, the server releases its semaphores. For this, the
  process events of PM give the process ID and tell if the slot is a
  thread.
* Each system call that is a cancellation point has the name `_sys_X` in
  libc. libpthread supplies `X`, which tests for cancellation and then calls
  `_sys_X`.
* `pthread_cancel` calls `_lwp_wakeup`, which interrupts the call of the
  thread with `EINTR`. For a call that waits in PM, PM ends the wait. For
  another call, PM does the steps of a caught signal, but sends no signal:
  it stops the thread, VFS and the process event subscribers end the call,
  and PM resumes the thread. Then libpthread sees the cancellation.
* `_lwp_suspend`, `_lwp_continue` and the CPU affinity calls are not
  available on MINIX: they return `ENOTSUP`.
* `libmthread` stays for the system services that use it.

## Threads of system services

A system service can make POSIX threads. A driver host
(`device-model.md`) uses them for the kernel threads, the taskqueues, the
callouts and the interrupt threads of the drivers.

* VM calls `sys_fork()` with `PFF_THREAD`. For a thread of a system
  process, the kernel gives the new slot a privilege structure of its own,
  with a copy of the privileges of the process: the kernel calls, the I/O
  ports, the memory ranges, the IRQ lines and the send mask. The processes
  that the process can send to can also send to the thread (the send mask
  is symmetric).
* The thread has its own endpoint, thus its own notifications, its own
  alarm (`sys_setalarm()`), its own interrupt hooks and its own
  asynchronous messages.
* `s_leader` of the privilege structure of a thread is the slot of the
  process. The I/O ports, the memory ranges and the IRQ lines of the
  process are also the resources of its threads: the kernel checks
  `sys_devio()`, `sys_vdevio()`, `sys_sdevio()`, `sys_irqctl()` and the
  memory query of VM (`sys_privquery_mem()`) with the privilege structure
  of the process. Thus a thread that starts before the PCI server gives a
  device to the process (`pci_reserve()`) can use the device.
* The thread can send to its process and to the other threads of the
  process, and they can send to the thread.
* The grants of the process are also the grants of its threads:
  `verify_grant()` uses the grant table of the process for a grant that a
  thread makes, and a thread can use a grant to the process.
  `sys_setgrant()` from a thread sets the grant table of the process.
* VM uses the call mask (ACL) of the process for a thread.
* The scheduler of the process also schedules its threads. PM asks SCHED
  to schedule the thread with the priorities of the process
  (`SCHEDULING_INHERIT`). If SCHED does not schedule the process, the
  kernel schedules it: then `sys_fork()` gives the thread the priority and
  the quantum of the process. A child never gets a higher maximum priority
  than its parent from SCHED.
* PM gives the thread the flag `PRIV_PROC`. When the thread ends, PM
  releases its slot with `sys_clear()`, and the kernel releases the
  privilege structure.
* The privilege structures are a limited resource (`NR_SYS_PROCS`). There
  is one for each process slot (`NR_PROCS`), because a driver can have
  many threads (for example the work queues of LinuxKPI). When no
  privilege structure is free, `pthread_create()` fails with `EAGAIN`.
  The test is `harness/guest/regress/svc_threads.c` (`regress` suite).
* RS restarts a crashed service with a live update into a replica: the
  kernel and VM swap the slots of the two processes. The thread slots name
  the slot of the process and do not move with a swap, thus VM refuses
  (`EBUSY`) to swap a process that has threads. RS then stops all
  instances of the service and starts it again with a new endpoint
  (`SEF_INIT_FRESH`). For the same reason, a live update of a service that
  has threads fails with `EBUSY`.
* Limits: the processes that RS starts after the thread cannot send to the
  thread. RS knows only the process: a signal for a thread goes to the
  signal manager of the process. The grant functions of `libsys` are not
  thread-safe: the threads of a service must lock around them.

## Park in the kernel

The mutexes and condition variables of libpthread park and unpark threads
for each wait and wake-up. A call to PM for each park and each unpark makes
PM the bottleneck of a program with many threads: a request to a driver
with threads (the i915 service) costs approximately 12 IPC calls to PM, and
PM runs on the boot CPU with a high priority. Thus the kernel does the
park and the unpark, and PM is not in the path.

* Two IPC traps, as `SENDREC`:

  | Trap | Registers | Effect |
  |---|---|---|
  | `PARK` | the endpoint to unpark first (or `NONE`), the address of a `struct minix_park` (or 0) | Stops the caller until an unpark, a stop of the caller, or the time-out. |
  | `UNPARK` | an endpoint, or a count; 0, or the address of an array of endpoints | Unparks one thread, or the threads in the array (at most `UNPARK_MAX`). |

* `struct minix_park` gives the time-out: the clock (`CLOCK_MONOTONIC` or
  `CLOCK_REALTIME`), the flag `TIMER_ABSTIME`, and the seconds and the
  nanoseconds.
* The result of `PARK` is `OK` after an unpark, `EALREADY` if an unpark
  came before the park, `ETIMEDOUT` after the time-out, and `EINTR` if PM
  or a tracer stopped the thread. `UNPARK` gives `ESRCH` for one thread
  that is not a thread of the process; in an array, the kernel ignores
  such an endpoint.
* A thread can unpark only slots with the same page table: the threads of
  its own process.
* The slot keeps the state in `p_park`: the flag `PARK_UNPARKED` (an unpark
  came while the thread did not park). A parked thread has the run flag
  `RTS_PARKED`. The time-out uses the kernel timer `p_park_timer` (clock
  ticks, as the PM time-outs).
* A stop of the slot (`RTS_PROC_STOP`, `sys_stop`) ends the park with
  `EINTR`. PM stops a thread before it delivers a signal and in
  `_lwp_wakeup`, thus a signal or `pthread_cancel` interrupts the park, and
  PM needs no new code. The return value is in the registers that the
  signal frame saves.
* An unpark makes the thread runnable with `RTS_UNSET()`: `enqueue()` puts
  it on the run queue of its CPU and sends an IPI if that CPU must
  schedule.
* A `PARK` that unparks a thread gives the CPU of the caller to that
  thread (`park_follow()`), if no other user process wants this CPU:
  `pthread_cond_wait` unparks the next owner of the mutex and parks in one
  call. Without this, each hand-off between two threads on two CPUs wakes
  the other CPU (approximately 19 microseconds in QEMU, against 1 with
  the move).
* `exit`, `fork` and the clear of a slot reset `p_park` and stop the
  timer.
* `_lwp_park`, `_lwp_unpark` and `_lwp_unpark_all` of libc use the traps.
  `_lwp_wakeup` stays a PM call: it interrupts calls in VFS too.

## SMP

When VM changes the page table of a slot, the kernel stops all slots that
use the same page table (`RTS_VMINHIBIT`), and each CPU that has this page
table loaded flushes its TLB before it returns to user mode
(`vminhibit_space_set()` in `do_vmctl.c`). The `forktlb` test of the
`threads` suite checks this.

## exec

`execve(2)` in a process with threads has two steps:

1. PM sends `VFS_PM_EXEC` with `VFS_EXEC_CHECK` for the calling slot. VFS
   finds the executable and checks its header, and does not change the
   process. If VFS gives an error, PM gives it to the caller, and the
   threads continue.
2. PM ends all threads (`EXEC_WAIT`). The exec occurs in the leader slot,
   because the leader slot is the process. If a thread that is not the
   leader called exec, PM first takes the leader out of its call: a call
   that waits in PM ends without a reply, and VFS ends a call that waits
   in VFS (`unpause()`). A signal for the process waits, as during a VFS
   call. When the last thread is gone, `exec_try()` sends `VFS_PM_EXEC`
   for the leader with the arguments of the caller. The threads share the
   address space, so these addresses are valid for the leader.

An error in step 2 is possible but rare, for example if the file is
removed between the two steps. If the leader called exec, it gets the
error in a process without threads. Else the caller is gone, and PM kills
the process. The `threxec` test of the `threads` suite checks the two
steps.

## Working directory, root directory and umask

These belong to the process. VFS keeps a copy in each slot, because a path
lookup uses them while it blocks. A call that changes them puts the new
values in the file descriptor table of the process. Each slot takes them at
the start of its next call, and a fork takes them for the slot that forks.
The `procdirs` test of the `threads` suite checks this.

## Stages

| Stage | Content | Test |
|---|---|---|
| 1 | TLS base in the kernel, `PM_SETTLS`, TLS in libc and `ld.elf_so`. | `__thread` works in a single-threaded program. |
| 2 | `VM_THREAD` and `vm_space`. | A thread slot runs in the address space of its leader. |
| 3 | `PM_THREAD_CREATE`, `PM_THREAD_EXIT`, `_lwp_create`, `_lwp_exit`, group exit, signals; `VFS_PM_THREAD`. | Two threads run at the same time. A blocking `read` in one thread does not stop the other. |
| 4 | `PM_THREAD_KILL`, the park calls, `libpthread` and `pthread.h`, thread-safe libc. | The `threads` suite of the harness passes. libc++ `std::thread` compiles and runs. |
