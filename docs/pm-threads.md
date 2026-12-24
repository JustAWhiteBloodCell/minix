# PM with threads: design

This document tells how PM (the process manager) handles calls on more than
one CPU at the same time, and how PM gets no fixed CPU. The general model is
in `service-threads.md`. The threads of VFS (`minix/servers/vfs/threads.c`)
are the example.

Status: steps 1 to 7 are done. PM also releases its lock for the calls to
SCHED in `fork(2)` and in an exit.

## Goal

* A call to PM runs on the CPU of the caller, if that CPU has a free thread
  of PM.
* Calls of different processes that only read, or that change only the
  caller, run at the same time.
* RS gives PM no CPU by default (`svc_cpu()` in `minix/servers/rs/utility.c`).

A single call can be a little slower. Calls of many processes must scale.

## Measurements before the change

`harness/guest/tools/pmbench.c`, QEMU with KVM, 4 CPUs, PM on CPU 1. The
time is the wall time divided by the calls of one process, in microseconds:
the median of 5 runs, with the lowest and the highest run. The host also did
other work.

| Operation | 1 process | 4 processes | 8 processes |
|---|---|---|---|
| `getpid` | 1.61 (1.48-1.69) | 10.92 (9.54-12.54) | 17.22 (14.49-20.46) |
| `sigmask` | 1.62 (1.57-1.85) | 10.99 (9.79-11.41) | 17.21 (15.14-18.40) |
| `signal` | 13.99 (12.94-15.17) | 159.77 (158.51-175.58) | 199.20 (168.78-215.03) |
| `fork` | 229 (161-253) | 704 (675-838) | 1395 (1319-1862) |
| `exec` | 909 (773-1121) | 3102 (2861-3216) | 5984 (5842-6459) |

`fork` with the smaller cost of a page and of the FPU state in VM and in the
kernel (the median of 12 runs): 118 with 1 process, 481 with 4 and 1256 with
8. This is the base for the steps below.

With calls that scale, the time of 4 processes is the time of 1 process. Four
processes that call `getpid(2)` together make fewer calls in one second
(366000) than one process (621000).

The CPU time of the services during the run with 4 processes, as a part of
the wall time:

| Operation | PM | VM | SCHED | Kernel task |
|---|---|---|---|---|
| `getpid` | 74 % | - | - | 43 % |
| `signal` | 78 % (54 % in the kernel) | - | - | 66 % |
| `fork` | 18 % | 49 % | 13 % | 35 % |

PM is the limit for `getpid`, `sigmask` and `signal`. PM is not the limit for
`fork`: threads in PM alone cannot make `fork` scale. VM (stage 5 of
`service-threads.md`) is the next limit.

## Threads and the lock

* The leader does the start of PM, the notifications (the clock and the
  signals of the kernel) and all work of SEF. The threads of a receive pool
  receive the calls and the replies of VFS.
* PM has the privilege flag `LEADER_IPC`, as VFS has. VM, VFS, SCHED and the
  drivers then get the messages of each thread from the endpoint of PM, and
  the kernel gives a reply to the thread that waits for it.
* The threads and the lock are in `libsys` (`srvthread.h`, `srvthread.c`), for
  each service that cannot use libpthread. PM has 8 threads (`PM_THREADS`) on
  amd64 and none on other architectures.
* PM cannot call itself to make its threads. It makes them with
  `thread_make_pm()` of `thread.c`, before it receives the first call. VFS does not
  need to know the threads of PM, because they do not call VFS as processes.
* One lock protects all state of PM (the PM lock). It has an exclusive mode
  and a shared mode, as the VFS lock has. A thread handles a call in exclusive
  mode, if the call is not in the list of shared calls.
* The state of one call (`mp`, `m_in`, `who_p`, `who_e`, `call_nr`) belongs
  to the thread that handles the call.

## Shared calls

A call in shared mode reads the state of all processes and changes only the
slot of the caller. A process has one call at a time in each slot, thus no
other thread changes that slot.

| Calls | Condition |
|---|---|
| `getpid`, `getuid`, `getgid`, `getgroups`, `getpgrp`, `getpgid`, `getsid`, `issetugid` | None |
| `clock_gettime`, `clock_getres`, `gettimeofday` | None |
| `sigpending`, `_lwp_self`, `sched_yield` | None |
| `sigprocmask`, `sigreturn` | The new mask lets no pending signal through, for the slot and for its leader. Else the thread changes to exclusive mode before it changes state. |

## A signal for a process with a call that waits for the lock

With one thread, PM handles a call to its end before it does other work. With
threads, this order is possible:

1. Process P calls `sigsuspend(2)`. Thread A receives the call and waits for
   the lock.
2. Thread B has the lock and sends a signal to P. PM knows of no call of P:
   it stops P and makes the signal frame.
3. Thread A gets the lock and suspends P. The handler of the signal does not
   run before the next signal comes.

A `sigreturn(2)` in step 1 is worse: it writes the old registers over the
signal frame.

PM cannot find such a call in its own state: the kernel gives the message to
thread A before thread A can write a flag. The kernel knows it: P waits for a
reply of PM. Thus the kernel extends the delay that it already has for a
process that sends a message (`MF_SIG_DELAY`, `do_runctl.c`):

* `SYS_RUNCTL` with `RC_STOP` and `RC_DELAY | RC_DELAY_REPLY` gives `EBUSY`
  also when the process waits for the reply of a call to the caller of
  `SYS_RUNCTL`. The kernel sends `SIGSNDELAY` when the process gets the reply
  (`sys_delay_reply_stop()`).
* PM uses `RC_DELAY_REPLY` only for a process that does not wait in a call that
  PM knows (`PM_SUSPENDED`, `VFS_CALL`, `EVENT_CALL`). For the other
  processes, PM uses only `RC_DELAY`.
* PM then has the flag `DELAY_CALL` for the process, and continues with the
  signal when `SIGSNDELAY` comes (`delay_done()`).
* The call can be one that PM does not answer now, for example `sigsuspend(2)`,
  `wait4(2)` or `execve(2)`. No reply then ends the delay. Thus PM calls
  `delay_done()` when it has handled such a call: it knows the call now. A stop
  with only `RC_DELAY` ends the delay in the kernel.
* The child of a `fork(2)` does not get the delay of its parent.

A forced stop (the exit of a process) does not wait. The thread that has the
call of the process then finds a slot that is in its exit or that has a new
endpoint, and drops the call. An endpoint that is not valid is thus not an
error of PM.

## Rules for the order of the work

* For each process and each thread, PM sends `VM_WILLEXIT` and gets its
  reply, then does `SYS_CLEAR`, then sends `VM_EXIT`. VM uses this order: after
  `VM_WILLEXIT`, it does not end a page fault or a call of the process. No
  other thread of PM can do one of these steps for the process in between.
* PM gets the reply to `VM_FORK` (or to the call that makes a thread) before
  it sends `VM_WILLEXIT` for the parent. PM releases its lock during `VM_FORK`:
  an exit, an exec or a signal of the parent waits until the parent has the reply
  to its `fork(2)` (`mp_busy`, `call_pending()`). PM reserves the slot of the
  child before it releases the lock (`slot_reserve()`).
* PM also releases its lock during `VM_EXIT`. The slot stays in use until VM
  replies.
* PM can wait for VM, SCHED and the kernel while it has the lock, because they
  do not wait for PM. PM does not wait for VFS, for RS or for a driver while it
  has the lock: they call PM. For example, VFS waits for PM when the signals
  that a kqueue watches change. `reboot(2)` calls the clock driver
  (`RTCDEV_PWR_OFF`), which must not call PM at that time.
* PM is in the boot image. Its threads start when VM and the kernel can make
  threads, and PM does not use libpthread: the start of the full C library
  calls VFS, and VFS waits for PM.

## Steps

Each step passes the `smoke`, `threads`, `regress` and `posix` suites with 4
CPUs, and has its own commit.

| Step | Work | Check |
|---|---|---|
| 1 | The state of a call goes into one structure for each thread. PM still has one thread. | The suites; `pmbench` gives the same times |
| 2 | Kernel: the delay of a stop for a process that waits for a reply | A regress check with a service that receives a call and stops the caller before it replies |
| 3 | The threads, the receive pool and the lock. All calls use exclusive mode. | A regress check that sends signals to processes that call `sigsuspend(2)`, `sigreturn(2)` and `fork(2)` all the time (`sig_calls`). It fails without step 2. `fork_sigdelay`: the child of a `fork(2)` can catch signals. |
| 4 | Shared mode for the shared calls | `pm_scale` measures the calls of 4 processes against the calls of 1 process. It fails with one thread in PM; it does not show the shared mode |
| 5 | Signals with fewer kernel calls in exclusive mode: a process that sends a signal to itself, or that unblocks a pending signal with `sigreturn(2)`, waits for the reply of PM, thus PM does not stop it and does not ask VFS to interrupt a call (`signals_itself()`) | `sig_self` checks the state after the handler; `pmbench signal` |
| 6 | PM releases the lock while it waits for VM in `fork(2)` and in an exit | `pm_fork_block` measures `getpgid(2)` during the forks and the exits of a large process. `fork_pending` sends signals to processes that fork, and ends them |
| 7 | No default CPU for PM in RS | The `apic` check of `svc_cpu`; the compile benchmark of `service-threads.md` must not become slower |
