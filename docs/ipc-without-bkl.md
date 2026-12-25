# IPC without the big kernel lock: design

This document gives the design of an IPC fast path that does not hold the
big kernel lock (BKL) exclusively. It is step 12 of `lock-removal.md` in a
smaller form: only the common message hand-offs and the copies between
processes leave the BKL. All other kernel paths use it as before.

## The problem

Measurements on 4 CPUs, QEMU with KVM, with the `HOLD` event of the kernel
event trace (`mxh up --ktrace lock`):

| Item | 1 process | 4 processes |
|---|---|---|
| `lseek(2)` (VFS only), time of each call | 1.40 us | 4.8 us |
| BKL hold of one kernel entry (median) | 0.23 us | 0.36 us |
| Part of the hold in `do_ipc()` | 0.11 us | 0.19 us |
| Part of the hold to select and prepare the next process | 0.08 us | 0.10 us |

One `lseek(2)` enters the kernel two times (the request and the reply of
VFS). Thus approximately 0.7 us of each call is serial on all CPUs, and 4
processes do only 1.2 times the work of 1 process. The VFS lock is not the
limit: the threads of VFS wait for it in 9 % of the samples, and for the
kernel in 35 %.

## Terms

| Term | Meaning |
|---|---|
| Exclusive mode | The BKL as it is: one CPU in the kernel. |
| Shared mode | A CPU in the kernel together with other CPUs in shared mode. No CPU is in exclusive mode at the same time. |
| Fast path | The code that runs in shared mode: a message hand-off between processes on the CPU of the caller, or a copy between processes. |
| Slow path | All other kernel code. It runs in exclusive mode. |
| Bail out | The fast path stops before it changes state, changes to exclusive mode, and runs the slow path from the start. |
| Owner | The CPU that can change a process slot in shared mode: the CPU `p_cpu` of the process. |

## The design

### 1. The BKL becomes a big-reader lock

The BKL gets two modes. Each CPU has a reader flag in its own cache line.

* Shared mode: the CPU sets its reader flag, then reads the writer flag. If
  a writer waits or holds the lock, the CPU clears its reader flag, waits
  until the writer flag is clear, and starts again. A CPU in shared mode
  does not write a cache line that other CPUs read for the lock.
* Exclusive mode: the CPU takes the writer spin lock, sets the writer flag,
  and waits until the reader flags of all other CPUs are clear.

A writer has priority: a CPU that wants shared mode waits while a writer
waits. Thus the fast paths cannot stop interrupts and kernel calls.

All code that takes the BKL now takes exclusive mode. Thus all code that
runs in exclusive mode sees the state of the kernel as before: no other CPU
runs kernel code at the same time.

### 2. What the fast path does

The fast path is on by default. The boot option `ipc_fast=0` stops it: then all
calls use the slow path. To test this, start a node with
`mxh up --boot-opt ipc_fast=0`, or run suites with
`mxh check --boot-opt ipc_fast=0`.

The entry of an IPC trap takes shared mode only for a call that can use the
fast path (`ipc_may_fast()`): a `SENDREC` or `POOLREPLYREC` of a process on
this CPU to a destination on this CPU, or a `SENDREC` to a service whose
receive pool has a thread that waits. For other calls the entry takes
exclusive mode, because the change from shared mode to exclusive mode costs
time. `do_ipc()` then tests if the fast path can do the call. If it cannot,
the CPU changes from shared mode to exclusive mode and runs the slow path. The
change is safe because the fast path changes no state before it decides.

The fast path does these calls in their common form:

| Call | Common form |
|---|---|
| `SENDREC` | The destination, or a thread of its receive pool, waits in a receive that accepts the message. The caller then waits for the reply. |
| `POOLREPLYREC` | The process that gets the reply waits for it. The caller then waits for its next message. |

The two kernel entries of a page fault have the same form
(`fast_pagefault()`, `fast_faultrec()`):

| Entry | Common form |
|---|---|
| Page fault of a process | A thread of VM (boot option `vm_threads=N`) waits on this CPU. The process then waits for the end of its page fault. |
| `FAULTREC` of that thread | The process waits only for the end of its page fault. The thread then waits for its next message. |

The tests before the entry (`ipc_may_fast()`, `pagefault_may_fast()`) do not hold
the lock. A different CPU can change the list of pool threads at the same time:
`pool_may_wait()` thus reads each link of the list one time.

The fast path bails out in each of these cases:

* The caller has a flag of system call tracing, a delayed signal, or a
  message to deliver (`MF_SC_*`, `MF_SIG_DELAY`, `MF_DELIVERMSG`).
* A process that the call changes is on a different CPU and must become
  runnable (that needs an IPI), or is the current process of a different
  CPU.
* A donation of priority changes a priority (see section 4).
* An asynchronous message (`SENDA`) or a notification waits for the
  receiver, or the message is from the kernel.
* A process has `RTS_VMINHIBIT`, `RTS_NO_ENDPOINT` or a flag other than the
  flags of the hand-off.
* A request donation (`p_requests`) ends (`end_requests()`,
  `drop_requests()`).
* The copy of the message from the caller fails.
* The threads of the pool that wait are all on other CPUs (see section 3).

### 3. Each CPU changes only its own processes

The fast path takes no lock other than the BKL in shared mode. In shared mode
a CPU changes only these objects:

* A process slot whose `p_cpu` is this CPU (the owner). `p_cpu` changes only
  in exclusive mode, thus two CPUs cannot be the owner of a slot at the same
  time.
* The variables of this CPU (`cpulocals.h`): the run queue, the list of the
  pool threads that wait on this CPU (`pool_waiting`), and the accounting.
* These fields of other slots, with atomic operations: `p_ipc_seq` of the
  leader of VFS, and `p_cpu_time_left` of the process that pays for the time
  (section 7).

The fast path can read the other slots. The fields that it reads there change
only in exclusive mode, or an old value does no harm.

Objects that all CPUs write are expensive also without a lock, because the
cache line moves between the CPUs. Thus the process slots and the variables of
each CPU start on their own cache lines.

#### The receive pool

Each CPU has a list of the pool threads that wait on it, of all services. A
call takes a thread from the list of the CPU of the caller. If there is none,
the slow path takes a waiting thread of a different CPU and moves it to the
CPU of the caller (`pool_follow()`): the caller waits for the reply, thus its
CPU is free. The thread then waits on that CPU for the next call. Thus the
threads of a service are not tied to CPUs, and a service that has a waiting
thread for each CPU gets one on each CPU that makes calls. Each thread must
wait with `POOLRECV` while it is idle: a thread that waits for something else
takes no call.

The threads of a service must also not wait for each other. VFS handles the
messages of drivers and services in the order of the kernel, but a call of a
user process does not wait for the messages before it (`msg_wait()` in
`threads.c` of VFS, `service-threads.md`).

### 4. Donations of priority

A `SENDREC` gives the priority of the caller to the server
(`donate()`, `end_donation()`). In the common case the caller is a user
process with a lower priority than the server: the donation changes only
the counter `p_donors` of the server, and no priority. The fast path does
these donations. It bails out if a donation would change the priority of a
process (`set_priority()`, `group_donations()`): these change the run queues
of other CPUs and scan the privilege table.

`p_donors` of a service counts only the donations with a higher priority than
the base priority of the service (`count_donations()`): only these can change
a priority. Thus a call of a normal user process to VFS does not write the
slot of the leader of VFS.

### 5. The run queues

The fast path changes only the run queue of its own CPU: it makes runnable
only a process that is on its CPU, and the caller blocks on its CPU. Another
CPU in shared mode does not change this run queue, and no CPU is in
exclusive mode. Thus the run queues need no lock of their own.

### 6. The exit to user mode

`switch_to_user()` after a fast path runs in shared mode when all of these
are true: the next process is on the run queue of this CPU, it has only
`MF_DELIVERMSG` of the flags that `switch_to_user()` handles, it has time
of its quantum, and the DTrace ring does not need the DTrace driver. Else
the CPU changes to exclusive mode first. The delivery of the message
(`delivermsg()`) writes only to the memory of the next process, whose page
table this CPU uses.

### 7. Time accounting

`context_stop()` runs in shared mode for the entries of the fast path. It
changes the counters of the current process and of its CPU. The process that
pays for the time (`charged_proc()`) can be a process that is not on this CPU:
the fast path subtracts from its `p_cpu_time_left` with an atomic operation.
`charged_proc()` reads the donations without a lock; a read during a change can
charge the wrong donor for one entry. The kernel accepts this.

All CPUs use the slot of the KERNEL process for the time in the kernel. In
shared mode a CPU keeps this time in its own variable (`kernel_unbilled`), and
adds it to the slot at its next exit in exclusive mode.

### 8. Copies between processes

`SYS_VIRCOPY`, `SYS_SAFECOPYFROM`, `SYS_SAFECOPYTO` and `SYS_VSAFECOPY` run
in shared mode (`kernel_call_shared()`). A copy reads the process table and
the page tables, and writes only the memory of a process. A copy that does not succeed starts
again from the beginning in exclusive mode: for example, only exclusive mode
can ask VM to handle a page fault, send a signal or print a message. To do a
copy two times is safe.

VM changes page tables in user mode, without the BKL. Before VM uses a page
again, it makes a kernel call or sends a message, and these use exclusive
mode: thus they wait until no copy uses the page. For this reason the kernel
calls of VM never use shared mode.

`SYS_VSAFECOPY` reads its vector in parts of 8 elements into a buffer on the
kernel stack, because the full vector (`SCPVEC_NR` elements) is too large for
the kernel stack. Network drivers use it for each packet that has more than
one buffer in lwIP.

### 9. What does not change

* The other kernel calls (`SYS_*`), interrupts, other exceptions, `SENDA`,
  `NOTIFY`, `PARK`, `UNPARK` and all IPC cases that are not in section 2
  use exclusive mode.
* IPC affinity (`follow_server()`, `return_home()`): the fast path handles
  only the case where the server is on the CPU of the caller. Then
  `follow_server()` does nothing.
* The order of the messages of one driver (`ipc_seq_add()`): the change of
  `p_ipc_seq` is atomic.

## Tests

* `harness/guest/regress/ipc_shared.c`: 8 processes make calls and copies at
  the same time, and check that each reply and each copy is their own. The
  `apic` suite runs it without the boot option, and checks with the event trace that
  the calls and the copies run in shared mode and that each idle worker of VFS
  waits for requests. It also checks that a thread of VFS that does not run for
  some time does not make the later calls park.
* The suites `smoke`, `regress`, `threads`, `posix`, `apic`, `net`,
  `dtrace`.
* `harness/guest/tools/poolbench.sh`: the calls to a service that does
  nothing else, with 1 to 8 clients. It measures only the kernel.
  `vfsbench` measures the calls to VFS.

## Measurements

`vfsbench OP NPROC CALLS` (`harness/guest/tools/vfsbench.c`) gives the time of
the test divided by the calls of one process. The table has this time in
microseconds on a real computer with 8 CPUs: the median of 9 rounds (3 boots with
3 rounds each), with the same build and the boot option off and on.

| Call | Fast path | 1 process | 2 | 4 | 8 |
|---|---|---|---|---|---|
| `getpid` | off | 1.47 | 2.37 | 4.76 | 9.54 |
| `getpid` | on | 1.43 | 1.67 | 1.82 | 2.38 |
| `lseek` | off | 1.90 | 2.77 | 4.95 | 10.34 |
| `lseek` | on | 1.88 | 2.39 | 2.60 | 3.34 |
| `fstat` | off | 2.44 | 3.83 | 7.19 | 15.07 |
| `fstat` | on | 2.48 | 3.12 | 3.34 | 4.41 |
| `stat` | off | 2.83 | 4.53 | 8.92 | 18.94 |
| `stat` | on | 2.93 | 3.54 | 3.73 | 5.06 |

One process needs the same time in both modes (at most 4% difference). With 8
processes, the system does 3 to 4 times as many calls in the same time. `fork(2)`
takes the same time in both modes, for 1 to 8 processes.

`poolbench.sh` gives the time of a call to a service that does nothing else. In a
QEMU node with 8 CPUs, the median of 3 rounds is 1.25, 2.30, 4.87 and 11.76
microseconds for 1, 2, 4 and 8 processes with the fast path off, and 1.04, 1.07,
1.12 and 1.32 with the fast path on: the kernel does these calls at almost the same
time.

## Open items

1. Only `SENDREC` to a service, the reply of a pool thread and page faults that
   a thread of VM handles use the fast path.
   The other calls use exclusive mode, and a CPU in exclusive mode stops the
   fast paths of all CPUs.
