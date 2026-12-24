# VM with threads: design

This document tells how VM (the memory manager) handles requests on more than
one CPU at the same time. It is stage 5 of `service-threads.md` and step 10 of
`lock-removal.md`. The threads of VFS (`minix/servers/vfs/threads.c`) are the
example. `pm-threads.md` is the design for PM, which is the largest caller of
VM.

Status: steps 1 to 6 are done. VM has threads only with the boot option
`vm_threads=N`. Each thread keeps a cache of free slab objects, thus the
threads take the slab lock once for a batch of objects.

## Goal

* A page fault, or a call to VM, runs on the CPU of the caller, if that CPU
  has a free thread of VM. VM has no fixed CPU.
* Requests for different address spaces run at the same time.
* A single request does not become slower than 10 %.

## Terms

| Term | Meaning |
|---|---|
| Space | An address space: the `vmproc` of a process that is not a thread, its regions and its page table (`vm_space()`). |
| Cycle | One `fork(2)`, `_exit(2)` of the child and `waitpid(2)` in the parent. |
| Leader | The first slot of VM. Its endpoint is the endpoint of VM. |

## Measurements

`pmbench fork` with a process of 178 pages, QEMU with KVM, 4 CPUs. The host
also did other work, thus the values change by 20 % between runs. The values
are medians, in microseconds.

The time of a cycle for each process:

| Processes | Without the changes of "Work in a cycle" | With them |
|---|---|---|
| 1 | 246 | 128 |
| 4 | 796 | 621 |
| 8 | 1814 | 1334 |

The CPU time of the services for each cycle (user mode, IPC and kernel
calls):

| Service | Without, 1 process | With, 1 process | Without, 4 processes | With, 4 processes |
|---|---|---|---|---|
| VM | 125 | 75 | 113 | 79 |
| PM | 44 | 34 | 43 | 41 |
| SCHED | 71 | 8 | 33 | 11 |

### Work in a cycle

VM gets three requests of PM (`VM_FORK`, `VM_WILLEXIT`, `VM_EXIT`) and three
page faults in each cycle, and makes 11 kernel calls. These rules keep the
work small:

* A CPU saves the state of its FPU before it becomes idle (`fpu_saved`). Then
  `SYS_FORK` and `SYS_SCHEDULE` do not stop a different CPU with an IPI. One
  such stop is 20 to 60 us. The `apic` suite counts the stops, and the check
  `fork_fpu` compares the FPU state.
* `pt_writemap()` writes one page with one walk of the page table.
* A region has its pages in a tree (`pageslots.c`), and the tree has no nodes
  for a part without pages. A stack has 1024 slots and a few pages. The nodes
  come from the slabs, not from the heap: the heap of VM can grow only in
  exclusive mode.

The time that stays is approximately 0.3 us for each page of the process: a
`phys_region` for each page of the child, two page table entries, and the free
of all this at the exit.

### Why threads in VM alone do not help a fork

With 4 processes, the system ends a cycle each 155 us. PM (41 us), VM (79 us)
and SCHED (11 us) use 131 us of this time, one after the other: PM has one
thread, and it waits for the replies of VM and SCHED. Thus VM gets at most one
request of PM at a time.

* Threads in VM alone let page faults, `mmap(2)`, `munmap(2)`, `brk(2)` and
  the memory requests of VFS run at the same time as a request of PM.
* `fork(2)` scales only when PM also does not hold its lock while it waits
  for VM (step 6 of `pm-threads.md`). Then PM (41 us) becomes the limit: 4
  processes end a cycle in approximately 165 us each, not 621 us.

Thus the two designs must come together. The order of the steps below gives a
gain for page faults first.

## Threads

* **The pool.** VM has one receive pool (`POOLRECV`, `service-threads.md`)
  with 2 threads for each CPU, and at least 4. The kernel sends a page fault
  from the CPU of the process (`mini_send()` in `pagefault()`), thus
  `pool_pick()` gives it to the thread of VM on that CPU.
* **The leader.** It does SEF, the notifications, `SIGKMEM` (the memory
  requests of the kernel, `do_memory()`) and the requests of RS. It takes the
  same locks as the pool.
* **The start of a thread.** PM cannot make a thread of VM with
  `VM_THREAD` in the usual way: `SYS_FORK` needs a parent that waits in a
  receive, and VM is the caller. `SYS_FORK` gets a case for a caller that
  makes a thread of itself (`PFF_THREAD` with its own endpoint). PM gives the
  slot numbers (`PM_THREAD_CREATE`). VM sends this request without a wait, and
  PM sends no reply: PM calls `VM_THREAD`, and VM handles this call as each
  other call. VM starts its threads at the first `fork(2)` of a user process,
  one at a time.
* **The boot option.** `vm_threads=N` starts N threads (at most 16). The
  default is 0: VM then has one thread, and RS accepts a live update of VM.
* **Memory.** A thread of VM must not have a page fault. The stacks and the
  state of the threads are static memory, and VM has all its pages before a
  thread starts. The page table of VM has one lock (`_brk()`,
  `vm_allocpages()`).
* **IPC.** VM gets the privilege flag `LEADER_IPC`, as VFS has. The replies,
  the asynchronous messages and the kernel calls of a thread then come from
  the endpoint of VM. The kernel compares with `VM_PROC_NR` in many places
  (`exception.c`, `proc.c`, `do_vmctl.c`, `do_copy.c`): each one must accept a
  thread of VM.
* **Live update.** RS cannot do a live update of a service with threads. With
  `vm_threads`, RS refuses the live update of VM (`ENOSYS`).
* **The end of a page fault.** VM lets the process run in the trap of its next
  receive (`FAULTREC`). A thread of the pool does this after it releases its
  locks. A different thread can then change the page table of the process while
  the process starts to run. `VMCTL_VMINHIBIT_TRY` does not stop a process that
  waits for VM, thus it is not sufficient here. The field `vt_fault_end` of the
  thread shows the process, and `pt_inhibit()` stops such a process with
  `VMCTL_VMINHIBIT_SET`.
* **A process that ends.** A thread can receive a request and then wait for the
  VM lock while a different thread handles `VM_WILLEXIT` or `VM_EXIT` of that
  process. After it gets the lock, it drops the request of a process that ends
  (`receive_pool()`).

## Locks

| Order | Lock | Protects | Kind |
|---|---|---|---|
| 1 | VM lock, shared or exclusive mode | All state. Exclusive mode is for the calls that are not in the list of shared calls. | The two-mode ticket lock of VFS |
| 2 | Space lock (`vm_busy`), one for each `vmproc` that is a space | Regions, page table, `vm_flags`, counters of the space | A flag that a thread tries to set: if it is set, the thread uses exclusive mode |
| 3 | Object lock | Memory objects (`memobj.c`), references to files (`fdref.c`), the queue of requests to VFS (`vfs.c`) | Lock that parks, one for each file |
| 4 | Cache lock | The hash tables and the LRU list of `cache.c` | Spin lock |
| 5 | Slab lock | The slabs of `slaballoc.c`, and `malloc` | Spin lock |
| 6 | Page lock | `free_pages_bitmap`, the page cache and the reserve of `alloc.c` | Spin lock |

Rules:

* A thread that holds a spin lock makes no kernel call and no IPC, and does
  not park.
* A request locks one space. Two spaces (`VM_REMAP`, the revoke of a memory
  object, a live update) need exclusive mode. `VM_FORK` locks only the
  parent: no other request can name the child before PM gets the reply.
* The page lock, the slab lock and the atomic counters cost time only in shared
  mode (`vt_shared`). A thread in exclusive mode is alone, and does not use them.
* The reference count of a `phys_block` is an atomic counter. A page
  with a count of 1 that is in a locked space is private to this thread,
  because a new reference needs a space, an object or the cache that has the
  page. The last reference frees the block.
* These become the state of one thread: `inhibited[]`, `fault_end`,
  `alloc_user`, and the static buffers of `do_info()` and `pf_errstr()`.

### The grace period of freed pages

`limbo[]` lets a freed page go when a kernel call that started after the free
ends (`alloc.c`). The count `kernel_call_count` of libsys does not show this
when two threads make calls: a call of thread A that started before the free
of thread B can end after it. In exclusive mode, only one thread makes kernel
calls, and the count is sufficient. Thus a page that a thread frees in shared
mode gets its count at the next entry to exclusive mode
(`alloc_limbo_stamp()`). A page fault uses shared mode only while there are
sufficient free pages and there is space in `limbo[]` (`alloc_shared_ok()`):
else it uses exclusive mode, which makes the pages free. A fork, an exit or a
change of a mapping can need many pages. It holds the number that it can use
before it changes state (`alloc_shared_hold()`): an estimate of the pages that
it allocates, and a limit for the pages that it frees.

## The order of the messages of PM

PM sends `VM_WILLEXIT`, waits for the reply, does `SYS_CLEAR`, and sends
`VM_EXIT` for each process. After the reply to `VM_WILLEXIT`, no thread of VM
can make a kernel call for the process that needs it to exist.

* `VM_WILLEXIT` takes the space lock, then sets `VMF_EXITING`. The lock waits
  for the requests of the space that are in progress. A page fault that waits
  for VFS does not hold the lock: it looks at the flag when it continues
  (`vm_is_ending()`).
* A thread makes all kernel calls that need the process before it releases the
  lock. There is one exception: `FAULTREC` ends a page fault in the trap of the
  next receive, after the release. PM can do `VM_WILLEXIT` and `SYS_CLEAR`
  between the two. `FAULTREC` then gives `EDEADSRCDST`, and the thread receives
  again. The generation in the endpoint prevents an effect on a new process in
  the slot. All other errors are a panic.
* This also applies to the reply to a call of a process that a signal ends:
  the reply can fail with `EDEADSRCDST`.
* `VM_EXIT` takes the space lock, then frees the space. PM uses the slot again
  only after the reply.
* Two threads of PM can send requests for two different processes at the same
  time. VM has no order between them. A `VM_FORK` of a process and its
  `VM_WILLEXIT` cannot come together: PM handles a call of the parent to its
  end before it lets the parent exit. `pm-threads.md` must keep this rule in
  its step 6.

## A stopped space

`pt_inhibit()` stops the space before a change of a page table entry that is
present, and `pt_inhibit_clear()` ends the stop before the next receive. With
threads, a thread ends its stops before it releases the space lock.
`VMCTL_VMINHIBIT_TRY` does not stop a process that waits for VM. The process
waits until the thread that has its request replies, and only this thread
replies. Thus the rule stays correct.

A fork changes the page table entries of the parent, and the child gets a copy.
A second thread of the parent process can run at that time on a different CPU.
This is the same with one thread of VM, and the stop of the space protects it.

## Requests to VFS

VM has one active request to VFS (`vfs.c`), and VFS must see the requests in
the order in which VM made them (a write-back before the close of the
descriptor). The queue and this rule stay, with the object lock. A callback
runs in the thread that receives the reply, and takes the space lock itself.
VM never waits for VFS while it holds a lock: VFS sends requests to VM and
waits for them.

A thread in shared mode sends no request to VFS. If it removes the last
reference to a file, the reference stays in a list, and the next entry to
exclusive mode closes the file (`fdref_reap()`). `request_shared()` makes this
entry before it sends the reply: VFS thus gets the close before the caller
continues. The close is for no process (endpoint `NONE`), because the process
can have ended.

## Shared calls

A region is private if it has anonymous memory, or a file without `MAP_SHARED`
(`region_is_private()`). Only user processes use shared mode.

| Request | Step | Locks | Note |
|---|---|---|---|
| Page fault on a private region | 5, 6 | Space | `pagefault_shared()`. A file page must be in the region |
| `VM_FORK`, `VM_WILLEXIT`, `VM_EXIT` | 6 | Space | `shared.c`. Exclusive mode if a region is not private, or if the process has a memory object |
| `VM_BRK`, `VM_MUNMAP`, `VM_MPROTECT`, private `VM_MMAP` without a file | 6, 7 | Space | `shared.c`. Exclusive mode if a region in the range is not private |
| Page fault on a file page in the cache, or that needs VFS | 7 | Space, object, cache | The space lock is free while VFS works |
| `VM_MMAP` of a file, `VM_EXEC_NEWMEM`, regions that are not private | 7 | Space, object | |
| `VM_GETRUSAGE`, `VM_INFO` | 7 | Space | `VM_INFO` copies out: the target must have its pages before the copy |
| `VM_MAPCACHEPAGE`, `VM_SETCACHEPAGE` | 7 | Space, cache | File systems |
| All others | | Exclusive mode | RS calls, memory objects, DMA, live update |

In `pmbench fork` and `pmbench exec`, more than 99 % of the calls of PM use
shared mode. Most calls of `munmap(2)` in an exec do not: the region is not
private.

`pagefault_shared()` examines the page fault before it changes state. In all
cases that it does not know, it changes nothing, and the thread does the page
fault from the start in exclusive mode.

### The kernel part of a page fault

A page fault enters the kernel two times: the exception, and the `FAULTREC` of
the thread of VM. Both run with the big kernel
lock in shared mode, as the fast path of IPC (`ipc-without-bkl.md`), if a thread
of VM waits on the CPU of the process. Else they use exclusive mode, and the
CPUs wait for each other.

The time of a page fault on new memory, in microseconds (`vm_parallel_fault`, 4
CPUs, QEMU with KVM on a host that did other work):

| Boot options | 1 process | 4 processes |
|---|---|---|
| `ipc_fast=0` | 2.1 to 2.6 | 5.4 to 7.3 |
| `vm_threads=4` | 2.0 to 2.6 | 3.5 to 4.1 |

If memory is low, VM takes pages from the cache (`cache_freepages()`). A thread
in shared mode that finds no free page changes to exclusive mode and starts the
request again. A request must thus not change state before it has its pages, or
it must be correct to do it twice.

## Steps

Each step passes the `smoke`, `threads`, `regress`, `dtrace` and `posix` suites
with 4 CPUs, and has its own commit. Each lock has a check that fails without
it.

| Step | Work | Check |
|---|---|---|
| 1 | The state of a request goes into one structure for each thread. The list of regions of a `phys_block` goes. VM still has one thread. | The suites; `pmbench` gives the same times |
| 2 | Kernel: a thread of VM can do all that VM can do; `SYS_FORK` of a thread by its own process. | The `vmthreads` suite of step 3 |
| 3 | The threads, the pool and the VM lock, in exclusive mode only, with the boot option `vm_threads`. | The `vmthreads` suite; `vm_exit_fault.c`: processes end at all points of their page faults, on all CPUs. It stops VM if a thread does not drop the page fault of a process that ended. |
| 4 | The page lock, the slab lock and the grace period of pages that a thread frees in shared mode. | `vm_parallel_fault.c` (`lock-removal.md`): 4 processes write their patterns; the free pages come back |
| 5 | The space locks, and shared mode for page faults without VFS. | `vm_parallel_fault.c` with `ipc_fast=1`: 4 processes that touch new memory take at most 2.3 times as long as 1 process |
| 6 | Shared mode for `VM_FORK`, `VM_WILLEXIT`, `VM_EXIT`, `VM_BRK`, `VM_MUNMAP` and the private `VM_MMAP` without a file. | `vm_fork_fault.c`: a thread forks while a second thread writes to its pages |
| 7 | The object locks and the cache lock: page faults and `mmap(2)` of files in shared mode. | `vm_cache_race.c` (`lock-removal.md`) |
| 8 | With step 6 of `pm-threads.md`: PM does not hold its lock while it waits for VM. | `pmbench fork 4` takes at most 2 times as long as `pmbench fork 1` |

Step 3 alone makes VM slower by the cost of the lock, and gives the page faults
of each CPU to a thread on that CPU. If step 3 makes a compile slower than 5 %,
steps 3 to 5 go to `master` together.

## Open items

* A child gets page table entries for all pages of its parent. A child that
  does `execve(2)` uses few of them. If VM leaves the entries of file pages
  out, the child has a page fault for each such page that it uses. Measure
  this against `pmbench exec` before the change.
* A live update of a service fails on amd64 in the transfer of the state, also for
  `ds` and `pm`, and RS starts the old instance again. The threads of VM thus do
  not remove a function that works.
* SCHED has one thread and does 11 us for each cycle. It becomes the next
  limit after PM.
