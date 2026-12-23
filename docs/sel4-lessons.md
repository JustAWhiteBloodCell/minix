# Lessons from seL4: design note

This note compares the design of seL4 with MINIX-CS. It gives the lessons
that apply to MINIX-CS, in the order in which we recommend to do them. It
is research only: no item in this note is approved for work.

The note uses the design principles of `roadmap.md`: servers are not tied
to CPUs, a system call must be able to run the server code on the CPU of
the caller, and all CPUs must stay busy. Scaling on many CPUs is more
important than a small gain in the time of one call.

## Summary

| Order | Lesson from seL4 | Change for MINIX-CS | Helps |
|---|---|---|---|
| 1 | A passive server runs on the scheduling context of its caller (MCS) | The donation of a call goes with the request, not with the server: one donation in each pending call, no donation pool | Principle 1, correct accounting, fewer bail-outs of the fast path |
| 2 | The fast path is short, has one combined test, and has the same effect as the slow path | Find the loss of `ipc_fast=1`, a check mode that compares the two paths, blocked processes out of the run queue | The fast path on by default |
| 3 | The kernel has invariants that a proof shows | A debug kernel checks the invariants of the slots, the queues and the donations; a model check of the lock-free protocols | Fewer SMP races, safe removal of the BKL |
| 4 | Bulk data goes through shared queues; IPC is only a signal (sDDF) | Block I/O and network data through single-producer single-consumer rings, with a signal only when a ring was empty | ZFS and UFS throughput, network |
| 5 | The kernel never allocates memory that the caller did not give (untyped memory) | Reserve before commit: no fixed pools that fail silently, no panic of VM when memory is full | Stability under load, ZFS ARC |
| 6 | A pending call is an object (the reply object) | The kernel keeps the pending calls of a server as objects that a new instance of the server can find | VFS recovery after a crash |
| 7 | The VMM is a user process for each guest | Keep the `bhyve.md` structure; an IOMMU domain is an object that one process owns | Linux driver domains |

The section "What not to take" lists the parts of seL4 that do not agree
with the goals of MINIX-CS.

## seL4 in short

seL4 is a microkernel of the L4 family. A machine-checked proof shows that
its C code implements its specification. Its state in 2025:

* **Kernel objects and capabilities.** All kernel objects (threads,
  endpoints, notifications, page tables, address spaces) are made from
  untyped memory that a user-level manager gives to the kernel. The kernel
  has no heap. A thread can use an object only through a capability.
* **IPC.** Synchronous IPC goes through endpoints. The kernel keeps no
  message queue: a sender blocks until a receiver takes the message. A
  short message goes in registers. A call (`seL4_Call`) and the reply and
  receive of the server (`seL4_ReplyRecv`) are the common pair. A badge on
  the capability of the client tells the server which client sent the
  message.
* **Notifications.** A notification is one word of bits. A signal sets
  bits and does not block. A thread waits for the word or polls it.
* **The IPC fast path.** A short C function handles the common call and
  reply. It tests all its preconditions first, and goes to the slow path
  if a test fails. It switches directly from the caller to the server,
  without the scheduler. The proof covers the fast path: it has the same
  effect as the slow path. A round trip takes a few hundred cycles on x86
  (301 cycles in one direction on a Haswell i7 in 2013).
* **MCS scheduling.** A scheduling context gives a thread a budget of
  CPU time in a period. A passive server has no scheduling context: on a
  call, the scheduling context of the caller goes to the server, and on the
  reply it goes back. A reply object keeps the state of the call and the
  chain of the donations.
* **SMP.** The SMP kernel uses one big kernel lock. The kernel paths are
  short, thus the lock is held for short times. A thread has one CPU
  (affinity). IPC to a thread on a different CPU goes through the slow path
  and an IPI. The SMP kernel is not verified. The agreed path to a verified
  multicore seL4 is a statically partitioned multikernel: one kernel
  instance for each CPU or group of CPUs, with separate resources.
* **Systems on seL4.** The Microkit builds static systems of protection
  domains. LionsOS uses it. Its drivers follow the seL4 Device Driver
  Framework (sDDF): each driver has one thread, and data goes through
  lock-free single-producer single-consumer queues in shared memory. A
  notification tells the other side that a queue has new entries.
  LionsOS reports network performance that is comparable with Linux.
* **Virtualization.** The kernel does the entry to the guest and the exit
  from it (VT-x, the Arm hypervisor mode). Each guest has its own virtual
  machine monitor (VMM) as a user-level process. A guest exit goes to the
  VMM as a fault message.

## What MINIX-CS already has

MINIX-CS already uses some of these ideas. This note does not repeat them
as work items.

| seL4 idea | In MINIX-CS | Where |
|---|---|---|
| Reply and receive in one call | `REPLYREC`, `POOLREPLYREC` | `amd64.md` D12 |
| Priority and time of the caller go to the server | Priority donation, `charged_proc()` | `amd64.md` D14 |
| Many threads wait on one endpoint | The receive pool (`POOLRECV`) | `service-threads.md` |
| A fast path for the common case, with bail-out | Shared mode of the big-reader lock | `ipc-without-bkl.md` |
| Lazy FPU switch, no FPU use in servers | `-mno-implicit-float` | `amd64.md` D12 |
| Data that does not need the server goes to a shared page | The shared time page | `amd64.md` D11 |
| Capabilities for memory | Grants and safe copies | `minix/kernel/system/do_safecopy.c` |
| The VMM in user mode | The `vmm` code in the `bhyve` process | `bhyve.md` |
| Drivers out of the kernel | All drivers are processes | MINIX 3 |

`amd64.md` D9 measured short messages in registers: the copy of a message
is less than 2 % of a round trip. MINIX-CS keeps the copy. The larger
costs are the kernel entry and exit and the `%cr3` load (D10, PCID).

## 1. The donation goes with the request

### What seL4 does

With MCS, a passive server has no CPU time of its own. A call gives the
scheduling context of the caller to the server thread that receives it.
The reply object records the donation. The reply gives the scheduling
context back. Thus the server always runs with the priority and the
budget of the client that it works for, and the kernel needs no search to
find who pays.

### What MINIX-CS does

D14 gives the priority of the caller to the server, and charges the time
to the donor of the highest priority (`charged_proc()`). These parts do
not agree with principle 1:

1. A server with more than one client charges the client of the highest
   priority, not the client of the current work (D14 "Limits").
2. The donations come from a fixed pool of `2 * (NR_TASKS + NR_PROCS)`
   entries. When the pool is empty, a request gives no priority, and no
   error tells about it.
3. The fast path bails out when a donation changes a priority
   (`ipc-without-bkl.md`, section 4).
4. The clock tick bills the time of a server to `bill_ptr`, the last
   billable process on the same CPU (`roadmap.md`, "SMP accounting"). When
   the server works on a different CPU, the client does not pay.
5. A pool thread keeps the quantum and the queue of SCHED as a user
   process, thus SCHED can move it to a lower queue for the work of its
   clients.

### Recommendation

1. Each thread can have only one pending `SENDREC`. Thus put the donation
   record in the slot of the caller (`p_call`), not in a pool. Remove the
   donation pool.
2. A pool thread that receives a request takes the donation of that
   request only. A pool thread has one request at a time, thus it charges
   exactly one client. This is the passive server of MCS for the receive
   pool.
3. A pool thread has no quantum of its own while it works for a client:
   `context_stop()` and the clock tick charge the client (the donor of the
   thread), on any CPU. The thread does not go to SCHED for an empty
   quantum; the client does.
4. Let the fast path do a donation that changes the priority of a pool
   thread on the CPU of the caller. Only the run queue of that CPU
   changes, which the fast path already owns (section 5 of
   `ipc-without-bkl.md`).
5. The leader and the threads that are not in the pool (the main thread
   of VFS, interrupts, notifications) keep the D14 rules.

Test: two clients of different priority call VFS on different CPUs at the
same time. The system time of each client includes the work of VFS for
it, and only that work. The check reads the times with `getrusage(2)`.

## 2. A fast path that is fast and has the same effect

### What seL4 does

The fast path of seL4 is one straight function. It reads the needed fields
once, tests all preconditions in a few combined tests, and changes state
only after all tests pass. It does not call the scheduler. The proof shows
that it has the same effect as the slow path. seL4 also does not keep
blocked threads or the running thread in the run queue ("Benno
scheduling"): an IPC that switches from the caller to the server does not
change a run queue.

### What MINIX-CS does

The fast path is off by default (`ipc_fast=1`). With the option, `lseek`,
`fstat` and `getpid` are 5 to 20 % slower on one process, also on one CPU.
The cause is not known. With 4 and 8 processes the fast path is much
faster (`ipc-without-bkl.md`, "Measurements"). The running process stays in
its run queue, thus `enqueue()` and `dequeue()` run on each switch
(`amd64.md` D12, step 3: 150 to 200 cycles with `mini_send()` and
`mini_receive()`).

### Recommendation

1. Find the loss on one process before other work on the fast path.
   Measure each part with the kernel event trace as D12 did: the test in
   `ipc_may_fast()`, the change to shared mode, the tests in `do_ipc()`,
   the work, and the exit. Look first for work that the fast path does
   twice (two tests of the same flags, a test and then a bail-out to the
   slow path, a cache line of another CPU that the test reads).
2. Make a check mode (boot option, debug builds only): after each fast
   path, the kernel compares the state of the changed slots with the state
   that the slow path makes. The `apic` suite and the `stress` suite run
   with it. This is the test form of the seL4 proof that the fast path has
   the same effect.
3. Remove the running process and the blocked processes from the run
   queue (Benno scheduling). Then an IPC that blocks the caller and makes
   the server runnable on the same CPU changes no run queue. Measure
   again: D12 found no gain from a direct switch only because the run
   queue work stayed.
4. When the fast path is faster on one process and on 8 processes on the
   NUC and in QEMU, make it the default.

## 3. Invariants and checks of lock-free code

### What seL4 does

The proof of seL4 needs invariants: for example, a thread that waits on
an endpoint is in the queue of that endpoint, and in no other queue. Each
kernel operation keeps the invariants. The proof found errors that tests
did not find.

### What MINIX-CS does

A full proof is not possible for MINIX-CS. But the SMP work has races that
are difficult to find: `test79` with 4 CPUs, the `arc4random` check after
`fork` (`roadmap.md`, "Open items of SMP" and "Notes"), and the crashes
of sibling threads when one thread forks. The fast path and the plan of `lock-removal.md` add
lock-free reads (`pool_may_wait()`, `cpu_has_other_user()`).

### Recommendation

1. Write the invariants of the kernel state as C functions: the flags of
   a slot agree with its queues, each slot is in at most one IPC queue,
   each donation is on the list of its receiver and counted in
   `p_donors`, a pool thread on `pool_waiting` of a CPU has `p_cpu` set to
   that CPU. A debug kernel (boot option) checks them at each exit from
   exclusive mode. The `stress` suite runs with the checks.
2. Check the small lock-free protocols with a tool before they go to the
   kernel: the big-reader lock, the pool list, and each step of
   `lock-removal.md`. A model checker for C11 atomics (for example GenMC)
   or a TLA+ model of the protocol is enough. Keep the model in the
   repository next to the design document.

## 4. Shared queues for bulk data

### What seL4 does

seL4 has no kernel message queue, and IPC carries only a few words.
LionsOS and the sDDF thus move data through shared memory: each pair of
components has two lock-free single-producer single-consumer queues (one
for free buffers, one for full buffers). The producer signals the consumer
only when the consumer waits, so many requests cost one signal. The
drivers do not copy the data.

### What MINIX-CS does

Each block request from a file system to a disk driver, and each request
from VFS to a file system, is one IPC message, and the data goes with a
grant and a safe copy. VFS sends with `SENDA` and waits for the reply in a
worker. `lock-removal.md` 2.3 counts about 4 kernel entries and 2 changes
of the lock holder for each request to a file system with threads. ZFS
issues many small I/O requests in parallel, and the ARC and the ZIO
pipeline expect a block layer with deep queues.

### Recommendation

1. For the block path (file system to disk driver), add a ring interface
   next to the message interface: a ring of requests and a ring of
   completions in a shared memory object, one pair for each client and
   each CPU of the client. The driver does not need a lock for a ring that
   has one producer and one consumer. The data stays in grants or in
   pages that the client gives once.
2. A signal (`notify` or `_lwp_unpark`) only when the other side waits,
   as in the sDDF. A busy driver takes the next request from the ring
   without a kernel entry.
3. Start with `virtio_blk` and NVMe, because their hardware queues have the
   same form. Then the file system threads of `libfbsdvfs` (UFS, ZFS).
4. Later, the same form for the network path (`lwip` and the Ethernet
   drivers).

The rings do not tie a server to a CPU: each ring belongs to a client CPU,
and any thread of the driver can serve it. This agrees with principle 1.

Test: `fio`-like reads and writes with 1, 4 and 8 processes on a node with
NVMe, before and after; the number of kernel entries for each request
from the kernel event trace.

## 5. No silent exhaustion of kernel and VM resources

### What seL4 does

The kernel never allocates memory for a thread. A user-level manager gives
untyped memory, and the kernel makes the object in it. Thus a kernel
operation cannot fail because a hidden pool is empty, and the policy for
memory is in user mode.

### What MINIX-CS does

The kernel and VM have fixed pools and limits that fail in other places:

* The donation pool gives no priority when it is empty (item 1).
* The process table has 261 slots; ZFS needs more (`zfs.md`, step 1).
* VM panics in `do_fork()` when user memory is exhausted, and a process
  that needs a page gets `SIGSEGV` while one process has all the memory
  (`roadmap.md`, "Notes").

### Recommendation

1. Before VM starts a change, it reserves all the memory that the change
   needs: the page tables and the region structures of the child of a
   `fork`. If the reservation fails, the call gives `ENOMEM` and changes
   nothing. Then `do_fork()` cannot fail half way.
2. Each fixed kernel pool either goes away (the donations, item 1) or
   gives an error to the caller when it is empty, and a counter that
   `mxh inspect` shows.
3. The ARC of ZFS gets its memory from VM through the same reservation, so
   that VM can take memory back from the ARC before it refuses a page to a
   process (`zfs.md`, "Memory for the ARC").

The full model of untyped memory does not fit MINIX-CS: VM is the manager
of memory, and its policy can stay in VM.

## 6. Pending calls as objects, for VFS recovery

### What seL4 does

In MCS, a server gives a reply object to each receive. The reply object
holds the state of the pending call. The server can keep it, give it to a
different thread, and reply later. Thus the state of a pending call is not
hidden in the stack of a server thread.

### What MINIX-CS does

VFS recovery after a crash is a roadmap item, not started, and it waits
for approval. When VFS stops, its user processes wait in `SENDREC`, and the
state of each call is in the memory of VFS (its workers and `fproc`).

### Recommendation

This is input to the design of VFS recovery, not a separate item.

1. The kernel already knows each pending `SENDREC` to a service (the
   caller waits with `p_sendto_e` or `p_getfrom_e` and the donation). Give
   a restarted service a kernel call that lists the pending calls to it,
   with the caller and the request.
2. A new VFS then does one of two things for each call: it does the call
   again (for calls that do not change state, or that VFS can do again
   with its saved state), or it gives `EINTR` or `ERESTART` to the caller.
3. Keep the state that VFS must save small and explicit, as the
   components of the sDDF do: the open files, the positions, the locks and
   the selects (`roadmap.md`). The pending calls then come from the
   kernel, not from the saved copy.

## 7. Virtual machines and the IOMMU

### What seL4 does

The kernel does the guest entry and exit. Each guest has its own VMM
process; the VMM of one guest cannot touch a different guest. An I/O
address space (IOMMU) is a kernel object that a capability controls.

### What MINIX-CS does

`bhyve.md` puts the `vmm` code in the `bhyve` process of each guest, and
keeps it apart from DRM and the drivers. This agrees with seL4.

### Recommendation

1. Keep the structure of `bhyve.md`.
2. For the Linux driver domains, make each IOMMU domain an object that one
   process owns, as the I/O address space of seL4: the process that owns
   the guest owns the domain of its devices, and only that process can map
   pages in it. Write this in `bhyve.md` before the pass-through step.

## What not to take

| seL4 part | Why not for MINIX-CS |
|---|---|
| A statically partitioned multikernel: one kernel and fixed resources for each CPU | It ties servers and resources to CPUs. This is against principle 1. MINIX-CS keeps per-CPU kernel state (run queues, timers, the pool list) but not per-CPU servers. |
| SMP with only a big kernel lock | The MINIX-CS kernel paths are longer than the seL4 paths, and the measurements show the BKL as the limit with 4 CPUs (`ipc-without-bkl.md`). `lock-removal.md` stays the plan. |
| Thread affinity: IPC to a thread on another CPU through an IPI | The receive pool moves a waiting thread to the CPU of the caller (`pool_follow()`). This is better for principle 1. |
| Capabilities for all kernel objects | A large change of all servers and of the POSIX layer. Grants already give capabilities for memory. Badges would save a lookup of `fproc` in VFS, a small gain. |
| A formal proof | Not possible for a kernel of this size with C and SMP. Items 2 and 3 give some of the value with tests. |
| Static systems (Microkit) | MINIX-CS is a general-purpose system with POSIX, `fork` and dynamic services. |
| Time protection (no timing channels between domains) | Useful for a secure system, but it has a cost on each domain switch. Look at it after the desktop and ZFS. |

## Sources

* Elphinstone and Heiser, "From L3 to seL4: what have we learnt in 20
  years of L4 microkernels?", SOSP 2013,
  <https://www.cs.yale.edu/flint/cs428/doc/L3toseL4.pdf>; and Heiser and
  Elphinstone, "L4 microkernels: the lessons from 20 years of research and
  deployment", ACM TOCS 2016, <https://doi.org/10.1145/2893177>.
* seL4 MCS tutorial (passive servers, reply objects, scheduling contexts):
  <https://docs.sel4.systems/Tutorials/mcs.html>.
* seL4 performance: <https://sel4.systems/performance.html>.
* Parker et al., the seL4 Device Driver Framework:
  <https://trustworthy.systems/projects/drivers/sddf-design.pdf>.
* Heiser et al., "Fast, Secure, Adaptable: LionsOS Design, Implementation
  and Performance", 2025: <https://arxiv.org/abs/2501.06234>.
* seL4 Summit 2025 abstracts (the statically partitioned multikernel):
  <https://sel4.systems/Summit/2025/abstracts2025.html>.
* McLeod, "Multiprocessing on seL4 with verified kernels", seL4 Summit
  2022: <https://sel4.systems/Summit/2022/slides/d1_07_Multiprocessing_on_seL4_with_verified_kernels_Kent_Mcleod.pdf>.
* Ge et al., "Time Protection: the Missing OS Abstraction", EuroSys 2019:
  <https://arxiv.org/abs/1810.05345>.
