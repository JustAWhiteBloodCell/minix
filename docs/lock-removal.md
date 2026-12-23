# Lock removal: design

This document gives the plan to remove locks from MINIX-CS, so that system
calls run on all CPUs at the same time. It covers the kernel, VFS, VM, PM
and the file systems. It gives an order of work, from the smallest risk to
the largest risk.

Other design notes that apply:

* `service-threads.md`: the receive pool, the threads of VFS, the VFS lock
  and the message order (`IPC_STATUS_SEQ()`, `msg_wait()`).
* `vm-threads.md`: the design of VM with threads (step 10).
* `kernel-threads.md`: the slots of threads, the park in the kernel, the
  stop of an address space (`RTS_VMINHIBIT`).
* `amd64.md`: D6 and D7 (the VM direct map), D10 (PCID), D12 (the cost of
  a kernel entry), D13 (concurrent calls to PM).

## Terms

| Term | Meaning |
|---|---|
| BKL | The big kernel lock (`big_kernel_lock` in `smp.c`). |
| Fine lock | A lock that protects one object or one CPU: a process slot, a run queue, a timer list. |
| Fast path | The frequent case of an operation. It takes only fine locks. |
| Slow path | The rare case of an operation. It can take a global lock. |
| Space | All slots that share one page table (the same `p_cr3`): a process and its threads. |
| Grace period | The time until each CPU has gone through a point where it holds no reference to an old object (RCU-like). |
| Owner | The one thread that changes an object. Other threads send it a message. The object needs no lock. |
| Cycle | One `fork(2)`, `execve(2)` and `exit(2)` of a small program, with `wait(2)` in the parent. |

## The state of the system

Measurements on 4 CPUs, QEMU with KVM:

| Item | Value |
|---|---|
| CPUs of PM, VM, MFS, devfs, RS | CPU 0 only |
| VFS | Kernel-thread workers on all CPUs, one lock with two modes (the VFS lock, section 2.1) |
| 4-job compile | CPU 0 is busy all the time; CPUs 1 to 3 are approximately 75 % idle |
| Kernel calls of VM in one cycle | Approximately 100: 48 `SYS_VMCTL` (23 `CLEAR_PAGEFAULT`, 12 pairs `VMINHIBIT_SET` and `VMINHIBIT_CLEAR`, 2 `SETADDRSPACE`), 24 `SYS_MEMSET`, 9 `SYS_PHYSCOPY` |
| Page faults in one cycle | 22 |
| `stat(2)`, 1 process | 16 us for each call |
| `stat(2)`, 4 processes | 0.67 s for 40000 calls: 16.75 us for each call. The throughput does not increase. |
| A call from CPU 1 to a service on CPU 0 | Approximately 2 us (`getpid(2)`) |
| One kernel entry and exit (D12) | 510 cycles; 110 cycles of these with the BKL |

The work is not parallel for these reasons:

1. All services that a cycle uses have one thread, and they are all on
   CPU 0.
2. The kernel runs only on one CPU at a time (the BKL).
3. VFS runs the calls that need the VFS lock in exclusive mode on one CPU at a
   time (section 2.1).
4. Each kernel call of VM holds the BKL. VM makes many kernel calls that it
   does not need on amd64 (see "VM").

The plan removes these limits in this order: fewer kernel calls first,
then fewer hand-offs, then smaller locks. A smaller lock comes only where
a test shows contention.

## Rules for all steps

1. Each step keeps the system correct with the BKL. A step that adds a
   fine lock first runs under the BKL, with assertions that the fine lock
   is held. Only a later step removes the BKL from the path.
2. Each lock has one written lock order. A debug build checks the order
   (see "Lock order").
3. Each step has a regress check that shows the race that the lock
   prevents. The check must fail when the lock is removed on purpose (a
   build option `LOCK_TEST_BREAK_<NAME>`), and pass with the lock.
4. Each step records the lock counts before and after (see step 0).
5. A message order that a protocol needs stays. The order of the messages
   of one driver to VFS (`IPC_STATUS_SEQ()`, `msg_wait()`) is an example.

## 1. The kernel

### 1.1 Where the kernel takes the BKL

The BKL is one spin lock (`SPINLOCK_DEFINE(big_kernel_lock)` in `smp.c`,
`BKL_LOCK()` and `BKL_UNLOCK()` in `spinlock.h`). The kernel holds it from
each entry to each exit:

| Site | File and function | Effect |
|---|---|---|
| Each kernel entry (system call, IPC trap, exception, interrupt) | `context_stop()` in `arch/i386/arch_clock.c` (called from `arch/x86_64/mpx.S` and `apic_asm.S`), for each process that is not `KERNEL` | Takes the BKL, then does the time accounting and `smp_sched_handler()` |
| Each exit to user mode | `switch_to_user()` in `proc.c`: `context_stop(proc_addr(KERNEL))` | Releases the BKL, then sends the IPIs of `ipi_pending` (`bkl_unlock()` in `smp.c`) |
| The idle loop | `idle()` in `proc.c` | Releases the BKL before the poll (`smp_idle_poll()`); takes it for `clock_idle_start()` on the boot CPU |
| The FPU trap | `copr_not_available_handler()` in `proc.c` | Holds the BKL through `context_stop()` |
| A synchronous request to another CPU | `smp_schedule_sync()` in `smp.c` | Releases the BKL while it waits for the other CPU, and does the requests for this CPU while it waits |
| Boot | `main.c`, `wait_for_APs_to_finish_booting()` in `smp.c`, `arch/i386/arch_smp.c` | Boot order |

Thus the whole kernel is one critical section. An IPC between two
processes on CPU 1 waits for a kernel call of VM on CPU 0.

### 1.2 The state that the BKL protects

| State | Where | Who changes it |
|---|---|---|
| Run flags and other flags of a slot (`p_rts_flags`, `p_misc_flags`) | `proc.h`, `RTS_SET()`, `RTS_UNSET()` | Any CPU. `RTS_SET()` and `RTS_UNSET()` also call `dequeue()` and `enqueue()`. |
| The run queues of each CPU (`run_q_head`, `run_q_tail`) | `cpulocals.h`; `enqueue()`, `enqueue_head()`, `dequeue()`, `pick_proc()` in `proc.c` | Any CPU: `enqueue()` uses the queue of `p->p_cpu`, not of the current CPU |
| The IPC state of a slot: `p_caller_q`, `p_q_link`, `p_sendmsg`, `p_delivermsg`, `p_getfrom_e`, `p_sendto_e` | `mini_send()`, `mini_receive()`, `mini_pool_receive()`, `try_async()`, `try_one()` in `proc.c` | The sender and the receiver, on any CPU |
| The receive pool of each CPU and the reply waits of a leader: `pool_waiting`, `p_reply_waiting` | `pool_add()`, `pool_pick()`, `rwait_add()`, `rwait_pick()` in `proc.c` | All threads of the service and all senders |
| The delivery number of a leader (`p_ipc_seq`) | `ipc_seq_add()` in `proc.c` | Each thread that receives from `ANY` for the leader |
| Priority donations | `donate()`, `end_donation()`, `group_donations()` in `proc.c` | The caller and the server; `group_donations()` walks all threads of VFS |
| IPC affinity: `cpu_guest[]`, `cpu_guest_call[]`, `p_cpu` of a guest | `follow_server()`, `park_follow()`, `return_home()`, `cpu_has_other_user()` in `proc.c` | Any CPU. `cpu_has_other_user()` reads the run queue of another CPU. |
| Pending notifications and asynchronous messages (`s_notify_pending`, `s_asyn_pending`) | `mini_notify()`, `mini_senda()`, `try_deliver_senda()` in `proc.c` | Any sender |
| The privilege table | `get_priv()`, `get_thread_priv()` in `system.c` | `SYS_PRIVCTL`, `SYS_FORK` of a thread |
| The kernel timers (`clock_timers`) | `set_kernel_timer()`, `reset_kernel_timer()` in `clock.c`; `timer_int_handler()` expires them on the boot CPU | `SYS_SETALARM`, the park time-out (`do_park()` in `park.c`) |
| The memory requests to VM (`vmrequest`) | `vm_suspend()` in `proc.c`; `VMCTL_MEMREQ_GET` in `do_vmctl.c` | Kernel copies that fault; VM |
| The stop of a space (`RTS_VMINHIBIT`, `MF_VMINHIBIT_SPACE`) and `tlb_flush_pending` | `vminhibit_space_set()`, `vminhibit_space_clear()` in `system/do_vmctl.c` | VM |
| The FPU owner of each CPU (`fpu_owner`) and the FPU state of a slot | `leave_cpu_fpu()` in `proc.c`, `smp_sched_handler()` in `smp.c` | Any CPU, with a synchronous IPI |
| Slot swap of a live update | `do_update.c` | RS through `SYS_UPDATE`: it changes two slots and all references |

### 1.3 Which paths need a global lock

| Path | Needs | Reason |
|---|---|---|
| Time accounting in `context_stop()` | No lock | It changes the current process of this CPU and the counters of this CPU (`kernel_ticks[cpu]`, `tsc_per_state[cpu]`). `charged_proc()` (D14) changes `p_cpu_time_left` of another slot: an atomic subtraction is sufficient. |
| `lwpctl_switch()`, the TLB flush, `restart_local_timer()` | No lock | Per-CPU state |
| FPU trap when this CPU has the FPU state of the process | No lock | Per-CPU state |
| Kernel calls without process state: `SYS_MEMSET`, `SYS_PHYSCOPY` and `SYS_ABSCOPY` between physical addresses, `SYS_GETINFO` of fixed data, `SYS_DIAGCTL` output | No lock | The direct map of the kernel reaches all memory (D7). The caller is a trusted service. |
| IPC between two processes on the same CPU, with a receiver that waits | The locks of the two slots and the run queue of the CPU | The two slots and one run queue change |
| IPC between two processes on two CPUs | The locks of the two slots and the run queue of the CPU of the receiver | As above, and an IPI (`smp_schedule()`) |
| A send that blocks | The locks of the two slots and a deadlock lock | `deadlock()` in `proc.c` follows the chain of `p_sendto_e` over many slots |
| Receive pool (`pool_pick()`, `mini_pool_receive()`) | The lock of the leader | The pool list belongs to the leader |
| `ipc_seq_add()` | An atomic increment of `p_ipc_seq` | One counter |
| Park and unpark (`park.c`) | The locks of the slots of one space; the timer lock of the CPU | Only threads of one process take part (`same_process()`) |
| Kernel calls that change only the caller (`SYS_SETALARM` of the caller, `SYS_SETTLS` of a thread of the caller) | The lock of the caller | |
| `SYS_SAFECOPY`, `SYS_VIRCOPY`, `SYS_VUMAP` | The grant table of the granter (read), the page tables of the two processes (read) | See "1.6 Copies and freed pages" |
| `SYS_VMCTL` with `CLEAR_PAGEFAULT`, `MEMREQ_REPLY`, `BOOTINHIBIT_CLEAR` | The lock of the target slot and its run queue | One slot |
| `SYS_VMCTL` with `VMINHIBIT_SET` and `VMINHIBIT_CLEAR` | The lock of the space | All slots of one space |
| `SYS_FORK`, `SYS_EXEC`, `SYS_CLEAR`, `SYS_KILL`, `SYS_STOP`, `SYS_RUNCTL`, `SYS_SCHEDULE` | The locks of the slots that they name, and the run queues | Two slots at most, plus `clear_endpoint()` |
| `SYS_PRIVCTL`, `SYS_UPDATE`, boot, panic, debug dumps (`ser_dump_proc()`) | A global lock in write mode | They change many slots or tables. They are rare. |

### 1.4 What replaces the BKL

| Lock | Protects | Kind | Order |
|---|---|---|---|
| `kglobal` | The rare paths of the last row above | Big-reader lock: a counter for each CPU for readers; a writer waits until all counters are 0. Each entry takes it in read mode: no shared cache line is written. | 1 (first) |
| `space_lock` (one for each space, in the slot of the leader) | The list of slots of the space, its CPU mask, its stop state | Spin lock | 2 |
| `ipc_dl_lock` | The chain that `deadlock()` follows | Spin lock, taken only when a send or receive blocks | 3 |
| `p_lock` (one for each slot) | The flags of the slot, its IPC state, its pool and reply lists, its donations, its park state | Spin lock. Two slots: the lower slot number first. | 4 |
| `rq_lock` (one for each CPU) | The run queues of the CPU, `cpu_is_idle`, `cpu_guest[cpu]` | Spin lock. Two CPUs: the lower CPU number first. | 5 |
| `tmr_lock` (one for each CPU) | The kernel timers of the CPU | Spin lock | 6 |
| `vmreq_lock` | `vmrequest` | Spin lock | 7 |
| Atomic bit operations | `s_notify_pending`, `s_asyn_pending`, `ipi_pending` | Lock-free | - |
| Atomic add | `p_ipc_seq`, `p_cpu_time_left`, the statistics counters | Lock-free | - |

Notes on the design:

* `RTS_SET()` and `RTS_UNSET()` require `p_lock` of the slot. They take
  `rq_lock` of `p->p_cpu` for `enqueue()` and `dequeue()`. A debug build
  asserts this.
* A change of `p_cpu` (`move_guest()`, `return_home()`,
  `smp_schedule_migrate_proc()`) needs `p_lock` of the slot and the two
  `rq_lock`s. The process must not be in a run queue.
* `cpu_has_other_user()` reads the run queue of another CPU without its
  lock. The result is a hint for IPC affinity: a wrong result costs time,
  not correctness. The read must use only one load of each pointer.
* `smp_schedule_sync()` waits for another CPU. The caller must release all
  spin locks except `kglobal` (read) before it waits, and it must continue
  to do the requests of other CPUs while it waits (`smp_schedule_sync()`
  does this).
  Otherwise two CPUs wait for each other.
* Each CPU keeps its own timers (`roadmap.md`, "SMP without the big kernel
  lock"). A park time-out goes on the list of the CPU of the thread. The
  boot CPU keeps only the clock and the timers of the clock task.
* `vminhibit_space_set()` scans the full process table (`BEG_PROC_ADDR` to
  `END_PROC_ADDR`: 261 slots) for slots with the same `p_cr3`, and
  `vminhibit_space_clear()` scans it again. The replacement: the kernel
  links the slots of a space in a list at `SYS_FORK` with `PFF_THREAD` and
  removes a slot at `SYS_CLEAR`. Each space keeps a CPU mask: the CPUs that
  have its page table loaded (`__switch_address_space()` sets the bit;
  the shoot-down clears it). The flush then goes only to these CPUs.

### 1.5 The IPC fast path

The fast path covers `SENDREC`, `REPLYREC`, `POOLREPLYREC`, `SENDNB`,
`RECEIVE` and `POOLRECV` when:

* the receiver waits for the message, or a message waits for the receiver;
* no slot is stopped for VM (`RTS_VMINHIBIT`, `RTS_PAGEFAULT`) or for a
  signal;
* the message does not need a VM request (`MF_DELIVERMSG` with a fault).

The fast path takes `kglobal` (read), the `p_lock`s of the two slots and
one `rq_lock`. All other cases go to the slow path, which takes the same
fine locks and also `ipc_dl_lock` when the caller blocks. Thus both paths
see the same state, and a mix of the two paths is safe.

A send to a leader with a pool (`pool_pick()`) and a reply to a waiting
thread (`rwait_pick()`) take `p_lock` of the leader and then `p_lock` of
the thread. The lock order by slot number applies. The leader of a service
has a lower slot number than its threads, but the sender can have any
number: the sender first unlocks and locks again in the order when its
number is higher than the leader.

### 1.6 Copies and freed pages

The kernel copies through its direct map. It finds the physical page with
a walk of the page table of the process in memory, not through the TLB
(`lin_lin_copy()` in `arch/x86_64/memory.c`). VM changes the page tables in
user mode, without the BKL.

Without the BKL, this order can occur:

1. CPU 1 walks the page table of process A for a copy into A, and finds
   page P.
2. VM on CPU 0 removes P from A, frees P, gives P to process B, and clears
   it.
3. CPU 1 writes into P. B sees data of the copy.

With the BKL, the clear of step 2 is `SYS_MEMSET`, which waits for the BKL, thus
for the end of the copy. When VM clears pages itself (step 1 of the order
of work), or when the kernel calls run without the BKL, this protection
does not exist.

The replacement is a grace period:

* Each CPU has a counter of kernel exits in a page that VM can read (the
  kernel information page).
* A page that VM removes from a page table that the kernel can walk goes
  to a limbo list, with a copy of all counters.
* VM takes a page from the limbo list for a new use only when each counter
  has changed, or the CPU is idle. Then no copy that started before the
  free can still run.

The test: `harness/guest/regress/freed_page_copy.c` (see section 5). With
the BKL, VM enters the kernel between most frees and the next use of a
page (the receive of the next request, or the stop of a space), thus the
race is too rare to show. Write the test with the steps that let kernel
copies run without the BKL (steps 11 to 13): then the grace period is the
only protection.

### 1.7 Fewer stops of a space

VM stops a space (`pt_inhibit()` in `minix/servers/vm/utility.c`) before it
changes an entry that is present (`pt_changes_present()` in
`arch/x86_64/pagetable_x86_64.c`). In a cycle this gives 12 pairs of
`VMINHIBIT_SET` and `VMINHIBIT_CLEAR`. In most of them, no slot of the
space can run:

* The caller of `fork(2)` waits in a call to PM, and PM waits for VM.
* The caller of `brk(2)`, `mmap(2)` and `munmap(2)` waits for the reply of
  VM.
* A process with a page fault waits (`RTS_PAGEFAULT`).
* An exiting process is stopped (`VMF_EXITING`).

Such a space does not need a stop. It needs only a TLB flush on the CPUs
that keep its page table loaded (`ptproc`, with lazy `%cr3`). The
replacement:

* VM keeps a page-table generation for each slot in a page that the kernel
  can read. VM increments it when it changes an entry that is present.
* `switch_to_user()` compares the generation of the space with the
  generation that this CPU loaded. If they are different, it reloads
  `%cr3`.
* VM makes the `VMINHIBIT` call only if the space has more than one slot
  (`vm_threads` of the leader), or if the slot is not the caller of the
  current request and not stopped.

This protocol is also the protocol of PCID (`amd64.md`, D10).

## 2. VFS

### 2.1 The locks of VFS

| Lock or state | Where | Protects |
|---|---|---|
| The VFS lock, exclusive mode (ticket lock) | `lock_take()`, `lock_give()`, `lock_wait()` in `threads.c` | All VFS state. A thread holds it while it runs VFS code and releases it only when it waits. |
| The VFS lock, shared mode | `shared_enter()`, `shared_leave()`, `thread_exclusive()` in `threads.c` | The state that only exclusive mode changes. Threads in shared mode run at the same time; each changes only the objects that it has locked. |
| The grant table (`grant_busy`) | `busy_enter()` in `threads.c`; `req_grant_direct()` in `request.c` | The memory grants, in shared mode |
| The vnode table (`table_busy`) | `busy_enter()` in `threads.c`; `use_vnode()`, `put_vnode()` in `vnode.c` | The buckets of vnodes, the reference counts and the choice of a free vnode, in shared mode |
| The message order | `msg_wait()`, `msg_done()` in `threads.c`; `IPC_STATUS_SEQ()` from `ipc_seq_add()` in the kernel | The order in which VFS handles the messages that the kernel gave |
| Three-level locks | `tll.c`; `lock_vnode()` in `vnode.c`, `lock_vmnt()` in `vmnt.c` | Vnodes and mount points across a wait |
| `fproc`, `filp` and `fdtable` mutexes | `lock_filp()` in `filedes.c`; the table lock of `kernel-threads.md` | One process, one open file, one file descriptor table |
| `bsf_lock` | `glo.h` | Block special files |
| `dmap` lock | `lock_dmap()`; `drv_sendrec()` in `comm.c` | One block driver, one request at a time |

**The two modes.** A thread in shared mode sets a flag of its own
(`vt_shared`) and then tests that no thread has or wants a ticket. A thread
that takes a ticket then waits until all flags are clear. Thus threads in
shared mode do not write a common cache line for the lock. If a thread has or
wants a ticket, a thread that wants shared mode takes a ticket too. When this
ticket has the lock, the thread sets its flag and gives the lock to the next
ticket at once. Thus the threads get the lock in order, and a call in
exclusive mode does not make the calls after it exclusive.

These calls of user processes start in shared mode
(`worker_call_shared()`): `read`, `write`, `lseek`, `close`, `fstat`,
`fcntl`, `getdents`, the limit calls, `open` without `O_CREAT`, `stat`,
`lstat` and `access`. These calls do not wait for the messages before them
(`msg_wait()`). The thread takes the mode, gives the call to its worker, and
then marks the message as done (`msg_done()`). The later messages of drivers and
services wait for this mark.

A call changes to exclusive mode (`thread_exclusive()`) before it does work
that shared mode does not permit: work on pipes, devices, sockets and
kqueues, the last close of an open file, `O_TRUNC`, file locks, and each wait
for a mutex or a three-level lock. This change is a point where other threads can
change the state of VFS, as a wait is. Thus a call that is not safe in shared
mode needs only one call of `thread_exclusive()` before the unsafe part. To
move more work to shared mode, give its state one of the replacements below.

**Lookups in shared mode.** Lookups on one file system run at the same time:
each has a read-only lock on the mount point (`lookup()` in `path.c`). After
the reply of the file system, `use_vnode()` finds the vnode of the file or
makes a new one. In the meantime, another process can open, change and close
the file. The size in the reply is then old. The vnode table has a time, which
is the count of last puts, and each bucket has the time of its last one. If a
last put in the bucket is later than the start of the lookup, `use_vnode()`
gets the attributes again (`req_getstat()`), while it has the lock of the new
vnode. The regress check `vfs_names` shows the loss of data without this step.

**Measurements** (`harness/guest/tools/vfsbench.c`, 4 CPUs, QEMU with KVM, mean
of 3 runs, microseconds for each call; the baseline has only exclusive mode):

| Call | 1 process, baseline | 1 process | 4 processes, baseline | 4 processes |
|---|---|---|---|---|
| `stat` | 11.1 | 8.4 | 43.1 | 23.5 |
| `open` and `close` | 8.3 | 6.9 | 37.1 | 20.4 |
| `read` | 6.1 | 4.7 | 20.1 | 13.2 |
| `fstat` | 5.9 | 4.7 | 19.5 | 13.0 |
| `lseek` | 1.42 | 1.59 | 4.4 | 4.5 |

Two limits stay:

* `lseek` of one process is 12 % slower. It does not go to a file system, thus
  it pays for the shared mode and gets no gain from it.
* 4 processes do only 1.4 to 1.5 times the calls of one process. The next
  paragraphs give the causes.

**The limits with 4 processes.** The table has the kernel event trace
(`mxh up --ktrace lock,sched,call`) of one call. The trace itself makes the
times longer. The host had other load, thus the values are approximate.

| Call, processes | Kernel entries | BKL held | Part of the time with the BKL held |
|---|---|---|---|
| `lseek`, 1 | 2 | 1.4 us | 47 % |
| `lseek`, 4 | 2 | 1.9 us | 100 % |
| `fstat`, 1 | 6 | 2.2 us | 50 % |
| `fstat`, 4 | 7 | 3.8 us | 89 % |
| `read`, 4 | 7 | 3.5 us | 87 % |
| `stat`, 1 | 11 | 5.8 us | 48 % |

* Calls that stay in VFS (`lseek`, `fcntl`): the BKL is the limit. With the
  IPC fast path (`ipc_fast=1`, `ipc-without-bkl.md`), which takes the BKL in
  shared mode, 4 processes do 2 to 3 times the calls of one process instead
  of 1.3 to 1.6 times.
* Calls that go to MFS (`fstat`, `read`): the fast path does not help. The BKL
  is held almost all the time, and MFS has one thread, which does three kernel
  entries for each `fstat`: the copy of the result, the reply and the next
  receive. Its own work, its kernel entries and its waits for the BKL together
  take 4.2 of the 4.3 us between two calls. Thus the calls go through MFS one
  after the other.
* The trace of `stat` with 4 processes is not usable. `stat` makes two
  requests to MFS and has the most kernel entries.

Thus fewer trips to the file system help more than a faster lock. The name and
attribute cache (section 2.4) removes the requests to MFS from `stat` and
`fstat`.

The global state that uses the VFS lock in exclusive mode (from `service-threads.md`, items 2,
5, 6 and 7):

| State | Where | Replacement |
|---|---|---|
| `fp`, `self`, `err_code` | `glo.h` | Thread-local (done on amd64) |
| `m_in`, `taker` | `glo.h`, `main.c` | Thread-local: each thread receives its own message |
| Counters `susp_count`, `reviving`, `sending`, `nr_locks` | `glo.h`; `queuemsg()`, `fs_sendmore()`, `send_work()` in `comm.c` | Atomic counters. `send_work()` walks all mount points only when `sending` is not 0; each `vmnt` gets its own queue lock. |
| The request queue of a mount point (`m_comm.c_req_queue`, `c_cur_reqs`) | `comm.c` | A lock for each `vmnt` |
| Free filp, select, lock and kqueue entries | `get_fd()` in `filedes.c` (linear scan of 1024 entries) | A free list with a lock for each table |
| The vnode table | `vnode.c`: buckets by `(fs_e, inode)`, one lock for the table | A lock for each bucket, if the table lock is busy |
| Reference counts (`filp_count`, `filp_selectors`) | `filedes.c`, `select.c` | Atomic counts |
| The deferred reply (`reply_msg`, `reply_dest`, `reply_r`) | `main.c` | A reply slot for each thread (`thread_reply_slot()`) |
| The early reply of a driver | `cdev.c`, `sdev.c` | Record the waiting worker before the send |
| The table of `asynsend` and the timers | libsys, libtimers | A lock in libsys for the asynchronous message table; one timer owner (the main thread) that the workers send requests to |
| The worker table | `worker_get()`, `worker_start()` in `worker.c` | A lock for the table; one worker number for each thread |
| Changes of `fproc` by the main thread for PM (`fork`, `setuid`, `exit`) | `main.c`, `misc.c` | The `fproc` lock. The main thread is the owner of the PM requests and takes the lock as a worker does. |
| The select table | `select.c` | A lock for the select table, and the `filp` locks |

### 2.2 The message order

The order of the messages of one driver must stay (`pty_poll_ready`,
`vfs_turn`). A thread takes the VFS lock in the order of the
delivery numbers. Thus all messages of all senders wait for each other.

With per-object locks, the order applies only to the dispatch step:

1. The thread waits until the threads with earlier delivery numbers have
   done their dispatch step (`msg_wait()`).
2. In the dispatch step, the thread finds the object of the message (the
   `fproc` of the caller, the `dmap` of the driver, the worker that waits
   for a reply) and puts the message in the queue of that object, or takes
   the lock of the object.
3. The thread ends its turn (`msg_done()`). The next thread starts its
   dispatch.
4. The thread does the work under the lock of the object.

The dispatch step is short (a lookup and a queue operation). Thus the turn
does not hold the threads for the length of a call. The messages of one
driver go to the queue of one object in the order of the delivery numbers,
thus their order stays.

### 2.3 Fewer hand-offs to file systems

A worker sends a request to a file system with `SENDREC`
(`fs_sendrec_direct()` in `comm.c`), and releases the VFS lock in the
meantime. The requests wait in the kernel, in the order in which they came.

A file system with more threads (`RES_THREADED`) replies in any order. If the
thread that receives a request also replies (`RES_DIRECT`), the kernel gives the
reply to the thread of VFS whose request that thread received
(`rwait_pick()`). For a file system with threads without `RES_DIRECT`, and for
the request that mounts a file system, a worker sends a request with
`asynsend3()` (`sendmsg()` in `comm.c`) and waits (`worker_wait()`). The reply comes to a
receiving thread of VFS, which takes the VFS lock and wakes the worker
(unpark). The worker then takes the VFS lock again. For each request to a
file system this costs approximately 4 kernel entries and 2 changes of the
lock holder.

The kernel gives a reply for a `LEADER_IPC` thread to the thread that waits
for it (`rwait_add()` and `rwait_pick()` in `proc.c`):

* The kernel does not take a message of a `SENDREC` as a reply
  (`is_thread_request()`): the request of a file system to VFS goes to a
  thread of the pool, and the request of a thread of VFS waits while the file
  system waits for a reply from VFS (regress check `vfs_callback`).
* A file system that sends a request to VFS during the call
  (`VMNT_CALLBACK`) sends it to the leader. A thread of the pool receives
  it. The worker that waits does not block it.
* If the file system stops, the kernel ends the `SENDREC` with an error
  (`clear_endpoint()`), as for an asynchronous request.

### 2.4 A name cache and an attribute cache

A `stat(2)` of a path makes two requests to the file system: `REQ_LOOKUP`
(`eat_path()` in `do_stat()`, `stadir.c`) and `REQ_STAT`. MFS is on CPU 0,
thus each `stat(2)` on CPU 1 to 3 crosses CPUs twice.

VFS has a name cache and an attribute cache (`cache.c`):

* The name cache maps `(directory inode, name)` to an inode. The attribute
  cache keeps the `struct stat` of an inode, or only its type, owner and
  permissions. The entries have no vnode and no reference in the file system.
* `stat(2)` and `lstat(2)` find a path in the caches: they check the search
  permission of each directory and go through mount points. The file system
  does the lookup of a path with `..`, with a symbolic link in it, with a name
  that is longer than 39 characters, or with a name that is not in the cache.
  Its reply to `REQ_LOOKUP` gives each name that it found
  (`PATH_GET_STEPS`), and VFS keeps them.
* All changes of names and attributes go through VFS. `request.c` removes the
  entries before it sends the request to the file system, and again after the
  reply. A read also changes the access time.
* A reply can be older than a change that a different thread makes at the same
  time. A counter increases at the start and at the end of each change. VFS
  keeps a reply only if the counter did not change after the request, and no
  change is in progress. Each set of the attribute cache has a counter, and
  the names have one counter.
* A file system tells VFS at mount time if VFS can keep its names and
  attributes (`RES_CACHE`). MFS and ext2 do. devfs, procfs, ptyfs and
  virtiofs do not: their names and attributes change without VFS.
* The caches have one short lock (`busy_enter()`). If it is busy in a trace,
  use a sequence counter for each set: then a reader does not write a shared
  cache line.

`stat(2)` of a path in the cache then runs only in VFS, on the CPU of the
caller, as `lseek(2)` does. The check `vfs_cache.c` makes changes in one process
and looks at the files in three others.

`vfsbench` on 4 CPUs of QEMU, in us for each call of a process (mean of 6 runs):

| Call | Processes | Without the caches | With the caches |
|---|---|---|---|
| `stat` | 1 | 8.3 | 2.4 |
| `stat` | 4 | 26.5 | 6.7 |
| `stat` | 8 | 49.8 | 22.4 |
| `fstat` | 1 | 4.6 | 2.0 |
| `fstat` | 4 | 13.9 | 5.5 |
| `fstat` | 8 | 29.8 | 16.1 |

`open` and `read` still make requests to MFS, and their times do not change.

### 2.5 One owner for each object

These objects of VFS have one owner thread, and need no lock of their own:

* The `fproc` of a process during a call: VFS does one call at a time for
  each process (`worker_assign()` in `worker.c`).
* The timers: the main thread is the owner. A worker sends it a request.
* The PM requests (`VFS_PM_*`): the main thread is the owner.

## 3. VM

### 3.1 The state of VM

| State | Where | Users in one cycle (estimate) |
|---|---|---|
| `vmproc[]` and the regions of each space (`vm_regions_avl`) | `glo.h`, `region.c`, `regionavl.c` | Each request and each page fault: approximately 50 |
| Physical blocks and their reference counts (`phys_block`, `phys_region`) | `pb.c`, `region.c` | Each copy-on-write fault and each fork |
| The page allocator: `free_pages_bitmap`, `free_page_cache[]`, `lastscan` (static) | `alloc_pages()`, `free_pages()` in `alloc.c` | Approximately 35 page allocations |
| The page cache (hash and LRU) | `cache.c` | Each fault on a file page |
| Memory objects | `memobj.c` | Graphics and shared memory, not the cycle |
| The slab allocator | `slaballoc.c` | Each new region and block |
| The stopped spaces (`inhibited[]`, `ninhibited`) | `pt_inhibit()`, `pt_inhibit_clear()` in `utility.c` | Each request that changes a present entry |
| The asynchronous message table | libsys `asynsend` | Each reply |

### 3.2 Kernel calls that VM does not need

VM has a direct map of all physical memory (`amd64.md`, D6 and D7; `DMAP()`
in `arch/x86_64/pagetable.h`). It reads and writes the page tables through
it. Yet VM asks the kernel to clear and copy pages:

| Call | Where | Count in a cycle | Replacement |
|---|---|---|---|
| `SYS_MEMSET` | `alloc_pages()` with `PAF_CLEAR` in `alloc.c`; `mem_file.c` | 24 | `memset(DMAP(addr), 0, size)` in VM |
| `SYS_PHYSCOPY` (`sys_abscopy()`) | Copy-on-write in `pb.c`; `region.c`; `pagetable_x86_64.c` | 9 | `memcpy()` through the direct map |
| `VMCTL_CLEAR_PAGEFAULT` | `handle_pagefault()` in `pagefaults.c` | 23 | The reply to the page fault and the next receive in one trap (as `REPLYREC`) |
| `VMCTL_VMINHIBIT_SET` and `CLEAR` | `pt_inhibit()`, `pt_inhibit_clear()` | 24 | Only for a space that can run (section 1.7) |

These changes remove approximately 80 of the 100 kernel calls of VM in a
cycle. Each kernel call costs at least one kernel entry (510 cycles) and
one hold of the BKL.

The clear of a page with `memset()` in VM costs the same time as in the
kernel. A pool of clear pages removes it from the path of a fault: a
thread of VM with a low priority clears free pages on an idle CPU, and
`alloc_pages()` takes a clear page from the pool for `PAF_CLEAR`. The pages
of the pool must have passed the grace period (section 1.6).

### 3.3 Locks for VM with threads

The main session makes VM run on more than one CPU. This is the lock plan
for it:

| Lock | Protects | Kind |
|---|---|---|
| `vm_space_lock` (one for each space, in the `vmproc` of the leader, `vm_space()`) | The regions, the page table and the stop state of the space | Mutex (sleeping lock: a request can wait for VFS or for a file system) |
| `pb_lock` (a table of 64 locks, selected by the address of the `phys_block`) | The reference count and the list of regions of a physical block | Spin lock |
| Per-thread page magazine | Up to 64 free pages for each VM thread | No lock: only its thread uses it |
| `alloc_lock` | `free_pages_bitmap`, the contiguous allocations, the refill and the drain of magazines | Spin lock, taken once for each 32 pages |
| `cache_lock` | The hash and the LRU of the page cache | Lock for each hash bucket, and one LRU lock. The LRU update is lazy (a flag on the page; the reclaim moves the page). |
| `memobj_lock` | The object table | Mutex |
| Per-thread slab | Free objects of each size for each thread | No lock; a global lock only for new slab pages |
| Per-thread stop list | `inhibited[]` of `utility.c` | No lock |

Rules:

* A request locks the spaces that it changes. `fork` locks the parent and
  the child, the lower slot number first.
* A page fault of a space goes to the VM thread on the home CPU of the
  process (the kernel uses the rule of `senda_cpu()`). Thus most faults of
  one space go to one thread, and the space lock has little contention.
* The magazines keep the page count correct: the free count that VM gives
  (`memstats()`) includes the pages in the magazines.

## 4. PM and the file systems

### 4.1 PM

PM has one thread. It owns the process table (`mproc[]`). It waits for VM
in `vm_fork()` (`do_fork()` in `forkexit.c`). It sends to VFS without a
wait (`tell_vfs()`).

| Item | Action | Lock |
|---|---|---|
| `getpid(2)` | libc keeps the process ID. `fork()` and `exec()` set it in the child. (`getpid.c` in libc sends a PM call for each call.) | None |
| `getppid(2)` | Stays a PM call: the parent can change when it exits. | None |
| `vm_fork()`, `vm_willexit()`, `vm_exit()` | PM sends the request to VM without a wait and handles the reply as a message, as for VFS. PM then never waits for VM. | None: PM stays the only owner of `mproc[]` |
| SCHED (`sched_start()`, `sched_stop()`) | SCHED stays one thread. It is not on the path of each call. | None |
| PM threads (D13, step 2) | In work: see `pm-threads.md`. PM is the limit for short calls and signals of many processes. | One PM lock with an exclusive and a shared mode |

With the owner model, all changes of `mproc[]` come as messages, and one
thread handles them. This removes the waits, but the calls of all processes
still go to one CPU. Thus PM gets threads: each call runs on the CPU of its
caller, and `pm-threads.md` tells how.

### 4.2 MFS and libminixfs

MFS has 8 pool threads (`pool.c` and `thread.c` of `libfsdriver`) and one lock
(`fsdriver_lock_shared()`, `fsdriver_lock_exclusive()`). Reads, `stat`, lookups
and putnodes that need only inodes and blocks in memory run in shared mode, at
the same time (`minix/fs/mfs/parallel.c`). They do not change the lists of inodes
and blocks: the count of references of an inode changes with atomic
instructions, and a block gets a mark that it was used (`lmfs_find_cached()`).
All other requests run in exclusive mode. The regress check `fs_parallel` tests
this.

Two limits stay:

* A request in exclusive mode keeps the lock while it waits for the disk. During
  a disk read, MFS does no other work (step 3 below).
* The kernel copies the data of a read under the BKL (`SYS_SAFECOPYTO`): large
  reads of different processes do not run at the same time (section 1).

Time of a lookup of a name that is not in a directory of 8000 names, on a QEMU
node with 4 CPUs (`vfsbench miss`, median of 3 runs, microseconds):

| Processes | One thread | 8 threads |
|---|---|---|
| 1 | 67 | 47 |
| 2 | 117 | 54 |
| 4 | 238 | 78 |
| 8 | 482 | 148 |

| Step | Action | Locks |
|---|---|---|
| 1 | The VFS caches (section 2.4) remove most `REQ_LOOKUP` and `REQ_STAT` requests. | None in MFS |
| 2 | Each mounted file system has its own MFS process, thus its own CPU. | None |
| 3 | MFS has pool threads with one FS lock (done). A thread releases the lock for block I/O (the model of VFS stage 4). | One FS lock |
| 4 | Only if a test shows contention: a lock for each inode, a lock for the block cache of libminixfs (hash and LRU, `find_block()`, `rm_lru()`), a lock for the bitmaps of the super block. | Fine locks |

One owner for each object: a request for inode N goes to the thread
`N mod T`. That thread owns the inode and needs no inode lock. The block
cache and the bitmaps stay shared and need locks. Use this model in step 4
if the inode locks show contention.

### 4.3 devfs and RS

devfs is a file system with names that change when drivers start and stop.
It stays one thread. The VFS name cache does not cache it until devfs tells
VFS about each change. RS is not on the path of a call. Both stay on CPU 0.

## 5. The locks: a summary

The counts are estimates from the code paths. Step 0 measures them.

* A `stat(2)` of a path with two components: approximately 15 kernel
  entries (the call to VFS, the copy of the path, two requests to MFS and
  their replies, two parks and two unparks, the copies of MFS, the reply).
* A cycle: approximately 300 kernel entries (100 kernel calls of VM, 22
  page faults with their traps, the calls of PM, the reads of the
  executable, the calls to SCHED, `wait(2)`).

| Lock | Protects | Cycle | `stat(2)` | Replacement | Risk | Test (guest program in `harness/guest/regress`) |
|---|---|---|---|---|---|---|
| BKL (kernel entries) | All kernel state | ~300 | ~15 | `kglobal` (read), `p_lock`, `rq_lock`, `tmr_lock`, `space_lock`, atomics | High | `ipc_storm.c`: 8 processes on 4 CPUs send numbered messages in pairs and to a pool service. FAIL for a lost, doubled or changed message, or a message out of order from one sender. |
| BKL in `vminhibit_space_set()` (261 slots, two scans) | The stop of a space | 12 pairs: ~6300 slot tests | 0 | Slot list and CPU mask of the space; no stop for a space that cannot run; page-table generation | Medium | `space_tlb.c`: thread A makes a page read-only with `mprotect()`; thread B on another CPU writes to it after the return. FAIL if the write does not fault. With 1 thread: the child of `fork()` must not see a write of the parent after the fork (extends `threads/forktlb.c`). |
| BKL for kernel copies against freed pages | Physical pages in use by a copy | ~35 page allocations | 1 to 2 copies | Grace period with limbo list | Medium | `freed_page_copy.c`: a thread reads a pipe into a buffer while another thread unmaps the buffer; at the same time a second process maps new memory again and again. FAIL if a new page is not all zero (print the offset and the byte). |
| `rq_lock` | Run queues | ~300 | ~15 | (new) | Medium | `park_ring.c`: 8 threads on 4 CPUs pass a token with park and unpark. FAIL if a park ends with `ETIMEDOUT` while the unpark count shows an unpark for it (a lost wake-up). |
| `p_lock`, pool and reply lists | IPC state of a slot | ~300 | ~15 | (new) | High | `ipc_storm.c` (above) and `threads/pool.sh` with 4 clients on 4 CPUs |
| `ipc_dl_lock` | The deadlock chain | Each blocking send | 0 to 2 | (new) | Low | `ipc_deadlock.c`: two processes on two CPUs send to each other at the same time. FAIL unless one of them gets `ELOCKED`. |
| `tmr_lock` | Kernel timers | ~5 | 0 | Timers for each CPU | Medium | `park_timeout.c`: 4 threads park with a time-out of 1 ms on 4 CPUs. FAIL if a park takes more than 50 ms or never ends. |
| VFS lock | All VFS state | ~40 | ~5 | Dispatch order only (`msg_wait()`) plus object locks | High | `vfs_fd_race.c`: 4 threads of one process `open()`, `dup2()` and `close()` at the same time. FAIL if two calls give the same descriptor, or a descriptor points to the wrong file. `pty_poll_ready` and `vfs_turn` must stay green. |
| VFS name and attribute cache | Names and attributes | ~10 | 2 | One short lock; counters of the changes | Medium | `vfs_cache.c`: one process changes files (`write`, `rename`, `unlink`, `link`, `chmod`); 3 processes `stat()` them. FAIL if a call that starts after a change gives the state before the change. |
| VFS hand-off to file systems | Replies of file systems | ~30 | 2 | `SENDREC` from the worker | Medium | `fs_crash_wait.c` (with an `svc_*` test service): a worker waits for a file system that stops. FAIL if the call does not end with an error within 5 s. |
| VM space lock | Regions and page table of a space | ~50 | 0 | (new, main session) | High | `vm_fork_fault.c`: thread A forks again and again while thread B writes to 64 pages on another CPU. FAIL if the child sees a page that differs from the parent at the time of the fork. |
| VM allocator | Free pages | ~35 | 0 | Per-thread magazines, `alloc_lock` once for each 32 pages | Medium | `vm_parallel_fault.c`: 4 processes on 4 CPUs touch 64 MB each and write a pattern of their PID. FAIL on a wrong pattern, or if the free page count after the exit differs from the count before by more than the magazine size. |
| VM page cache | Cached file pages | ~10 | 0 | Bucket locks, lazy LRU | Medium | `vm_cache_race.c`: 4 processes map the same file and read it while one process writes it with `write()`. FAIL if a reader sees data older than a `write()` that returned before its `mmap()`. |
| MFS (one thread) | Inodes, blocks, bitmaps | ~20 requests | 0 to 2 requests | Owner model; FS lock later | Low at step 1 | `mfs_parallel_rw.c`: 4 processes write and remove files in one directory. FAIL if the free block count after the removal differs from the count before. |
| PM (one thread) | `mproc[]` | ~10 requests | 0 | Owner model; no wait for VM | Low | `pm_parallel_fork.c`: 4 processes fork, exit and wait in loops. FAIL if `wait()` gives a wrong child or status, or the process count does not come back to the start value. |

Each test sets an `alarm(2)`, writes a `FAIL:` line for each failure, and
exits with a status that is not 0 when a check fails. Each test gets an
entry in `REGRESS_CHECKS` in `harness/mxh/suites.py`. The `threads` suite
keeps `forktlb`, `pool`, `park` and `tracestop`.

## 6. Lock order

| Order | Lock |
|---|---|
| 1 | `kglobal` |
| 2 | `space_lock` |
| 3 | `ipc_dl_lock` |
| 4 | `p_lock`, lower slot number first |
| 5 | `rq_lock`, lower CPU number first |
| 6 | `tmr_lock` |
| 7 | `vmreq_lock` |

* A debug build records the locks that each CPU holds. It panics if a CPU
  takes a lock with an order number lower than a lock that it holds, or a
  second lock of the same kind in the wrong order.
* No CPU waits for an IPI reply (`smp_schedule_sync()`) while it holds a
  lock other than `kglobal` in read mode.
* No CPU holds a spin lock in user mode or across a kernel exit.

## 7. Order of work

The steps go from the smallest risk to the largest. Each step has its own
commit, its test, and the `smoke` suite and the suites that apply.

| Step | Work | Owner | Risk | Expected gain |
|---|---|---|---|---|
| 0 | Count the lock holds for each lock (kernel event trace `lock`, `bklwait`, counters in VFS and VM) for a cycle and for `stat(2)`. Record the baseline. | Any | None | The counts of section 5, measured |
| 1 | VM clears and copies pages through its direct map, with the grace period of freed pages (section 1.6). Done: the limbo list in `alloc.c` ends the grace period at the next entry of VM into the kernel; the dtrace check `vmclear` counts the calls. | Main session (VM) | Low | 38 fewer kernel calls of VM in each fork, exec and exit (measured); `mmap 4` of `service-threads.md` 16 % faster |
| 2 | The reply to a page fault and the next receive in one trap. Done: the IPC call `FAULTREC` (amd64), `sef_fault_receive_status()`; the dtrace check `vmfaults` counts the calls. | Main session (VM), kernel | Low | 23 fewer kernel entries in each cycle; measured: 371 instead of 4787 `SYS_VMCTL` calls for 4000 page faults |
| 3 | The slot list and the CPU mask of a space; no stop for a space that cannot run; page-table generation. Part done: `VMCTL_VMINHIBIT_TRY` does not stop a space with one process that waits for VM; the dtrace check `vminhibit` counts the stops (3 in a cycle instead of 23). | Kernel, VM | Low to medium | Up to 24 fewer kernel calls and ~6300 fewer slot tests under the BKL in each cycle; 20 fewer calls measured |
| 4 | Put the services with one thread on different CPUs (VM, MFS, PM), with the `cpu` configuration of SCHED and RS. Measure the compile benchmark of `service-threads.md` with and without. Done: the boot option `svc_cpu` of RS (`mfs=2,pfs=3`), without a default. PM and MFS have threads on all CPUs: 32 compiles with 4 jobs take 1.05 s, and 1.18 s with `pm=1`. `mfs=2,pfs=3` gives no gain for compiles, file calls and pipes (20 pairs of runs at the same time on two nodes); the `apic` check "the boot option svc_cpu puts services on its CPUs". VM stays on the boot CPU. | Any | Low | CPU 0 is not the only busy CPU. Each crossing costs ~2 us, thus keep the result only if the benchmark is faster. |
| 5 | Shrink the BKL: take it in the call handlers, not in `context_stop()`; no BKL for the time accounting, the local FPU trap, and the calls without process state. | Kernel | Low | ~100 fewer cycles under the BKL for each entry; `SYS_MEMSET` and `SYS_PHYSCOPY` of drivers on all CPUs |
| 6 | libc keeps the process ID; PM does not wait for VM. | PM, libc | Low | Fewer calls to CPU 0; PM can do short calls during a fork |
| 7 | VFS: a worker sends to a file system with `SENDREC` (section 2.3). Done for the file systems with one thread; the regress check `vfs_callback`. | VFS session | Medium | ~4 fewer kernel entries and 2 fewer lock hand-offs for each request to a file system |
| 8 | VFS: name and attribute cache (section 2.4). Done for MFS and ext2; the regress check `vfs_cache`. | VFS session | Medium | `stat(2)` of a cached path does not go to MFS: 2.4 us instead of 8.3 us, on the CPU of the caller |
| 9 | VFS: object locks for the global state (section 2.1); the VFS lock becomes the dispatch order only (section 2.2). Part done: the shared mode of the VFS lock for calls on open files, `open(2)`, `stat(2)` and `access(2)`; the regress checks `vfs_shared` and `vfs_names`. Next: calls that change names (`open(2)` with `O_CREAT`, `unlink(2)`, `rename(2)`). | VFS session | Medium to high | VFS calls of different processes run at the same time |
| 10 | VM: threads with the space lock, magazines, the clear-page pool, the cache locks (section 3.3). | Main session (VM) | Medium to high | Page faults and `brk(2)` of different processes on all CPUs |
| 11 | Kernel: `p_lock`, `rq_lock`, `space_lock`, `tmr_lock` under the BKL, with assertions and the lock order check. | Kernel | Medium | None alone: it prepares step 12. The assertions find the paths that change state without the fine lock. |
| 12 | Kernel: the IPC fast path, park and unpark, and the kernel calls that change only one slot, without the BKL. | Kernel | High | IPC and park on all CPUs at the same time. The VFS workers and the pool threads do not wait for each other in the kernel. |
| 13 | Kernel: timers for each CPU; the other kernel calls; the BKL becomes `kglobal` (read for each entry, write for `SYS_UPDATE`, `SYS_PRIVCTL`, boot, panic). | Kernel | High | No global lock on the path of a system call |
| 14 | MFS pool threads with an FS lock; PM threads (D13). Only if step 0 shows that MFS or PM is the limit after steps 1 to 13. | FS, PM | Medium to high | File system calls on all CPUs |

The top three items:

1. Step 1: VM clears and copies pages through its direct map. It removes a
   third of the kernel calls of VM, needs no new lock, and the grace period
   of freed pages is necessary for all later steps.
2. Steps 2 and 3: fewer kernel entries for page faults and for the stop of
   a space. Together with step 1, VM makes approximately 20 kernel calls in
   a cycle instead of 100, and the process table scan under the BKL goes.
3. Step 8 with step 7: the VFS name and attribute cache, and `SENDREC` from
   the worker. `stat(2)` then runs on the CPU of the caller, and the
   requests that remain for MFS cost fewer kernel entries.

The kernel without the BKL (steps 11 to 13) gives the largest gain at the
end, but it has the largest risk. It comes after the steps that remove
work from CPU 0, because the measurements show that CPU 0 is the limit,
not the BKL alone.
