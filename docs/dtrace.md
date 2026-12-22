# DTrace

This document gives the design of DTrace for MINIX-CS. DTrace lets a user
attach small programs (D scripts) to probe points in the running system.
The probes cost almost nothing while they are disabled.

## Goals

* Find the causes of problems on a running node without a rebuild: slow IPC,
  a server that does not answer, a process that waits for a long time.
* Give the harness a tool to measure and to examine the system. Suites can
  check a trace, and a capture of a stuck node contains the last events
  (the flight recorder).
* Measure the performance work: the IPC fast path (D12 in `amd64.md`),
  concurrent calls to PM (D13), priority donation (D14) and the time page
  (D11).
* Run the NetBSD DTrace programs without changes: `dtrace(1)`, `libdtrace`,
  the D language and the CTF type data. MINIX-CS gives the kernel and
  device interface that `libdtrace` expects.

amd64 is the target. i386 is not a goal.

## The tools that MINIX has now

| Tool | What it does | Limits |
|---|---|---|
| `trace(1)` | Shows the system calls of a process, with ptrace. | One process. It stops the process at each call. It does not see the servers. |
| Statistical profiling (`profile`, `sprofalyze`) | Samples the program counter at a fixed rate. | Samples only. No arguments, no events. |
| IS debug dumps | Show the process table and other kernel tables. | A snapshot. No history. |
| `mxh capture`, `mxh inspect` | Save the memory of a stopped node, and examine it with GDB. | No history of the events before the stop. |

DTrace adds events with arguments, filters (predicates) and aggregations, for
all processes and servers at the same time.

## How DTrace works on NetBSD and FreeBSD

* `dtrace(1)` compiles a D script into DIF, the bytecode of DTrace.
  `libdtrace` sends the DIF to the kernel through ioctl calls on
  `/dev/dtrace/dtrace`.
* The kernel has the DTrace framework. It holds the list of enabled probes
  and their actions, runs the DIF at each probe, and writes records into a
  buffer for each CPU.
* DIF is safe to run in the kernel: it has no backward branches, and the
  framework checks each memory load. A load that faults stops the action,
  not the kernel.
* Providers create the probes: `fbt` (function entry and return), `sdt`
  (static probes in the source code), `syscall`, `profile` (a timer), and
  `fasttrap` (`pid` and USDT probes in user programs).
* `libdtrace` reads the buffers, and prints the records and the aggregations.
* The CTF data (compact type data in each binary) gives the types of the
  probe arguments to the D compiler.

## Decisions

### T1. Where the DIF runs

On MINIX most of the operating system is in user-space servers. A probe
in PM or VFS fires in a server process, not in the kernel.

Decision: the DTrace framework runs in the `dtrace` driver. The kernel
only writes probe records.

1. When the driver enables a kernel probe, the kernel writes a record each
   time that the probe fires. The record goes into a ring buffer of the
   CPU. A record has the time (TSC), the CPU, the endpoint and the name of
   the process, and five arguments (`struct dtk_record` in
   `<minix/dtrace.h>`).
2. The driver reads the rings with the kernel call `SYS_DTRACE`, at each
   clock tick and before each ioctl call. When a ring becomes half full,
   the kernel sends a clock notification to the driver at the next return
   to user mode, and the driver reads the rings at once. Thus a burst of
   events that is shorter than a clock tick does not fill the ring.
3. For each record, the driver calls `dtrace_probe()` of the framework, with
   the context of the record: `execname`, `pid`, `cpu` and `timestamp` are
   the values of the record.
4. The probe is synchronous and the delivery is asynchronous. The record
   has the state at the event, thus the actions that run later get the
   values of the event. Stacks are an example (see "Stacks").

The framework is `dtrace.c` of NetBSD without changes to its logic. The
driver gives it the kernel interfaces that it uses
(`minix/drivers/system/dtrace/kshim`, `dtrace_minix.c`).

Reasons:

* The kernel part is small: approximately 150 lines. It has no DIF
  interpreter.
* A disabled probe costs one load and one branch.
* The framework and `libdtrace` are the NetBSD code. Thus the D language,
  the aggregations and the buffers work as on NetBSD.

Limits:

* An enabled probe writes a record for each event. A predicate does not
  make the event cheaper, because the predicate runs in the driver.
* The probe actions run later than the event: at the next clock tick or
  ioctl call. Thus an action cannot stop the process at the event, and an
  action gets only the state that the record has.
* If a ring buffer is full, the kernel loses records. The driver writes the
  number of lost records to the console when the last tracing state closes.
* The `profile` provider counts clock ticks. Its rate is at most the clock
  frequency (`hz`), and the interval is a number of ticks. An idle CPU
  stops its clock, thus `profile-N` does not fire on an idle CPU.
* `copyin()` and `copyinstr()` read the memory of the process of the
  record when the action runs. The memory can have changed after the event.
  The driver does not write into processes in probe context
  (`copyout()` gives an error).

Stacks:

* The kernel records the stacks when the probe fires, and `stack()` and
  `ustack()` read them from the record later. The kernel stack has at most
  8 frames (`DTK_KSTACK`), and the user stack at most 16 frames
  (`DTK_USTACK`). The driver symbolizes nothing: `dtrace(1)` does that.
* Only probes with a `stack()` or `ustack()` action record stacks. After
  each ioctl call of a consumer, the driver examines the actions of the
  enabled probes (`dtrace_probe_has_action()`) and sets the flags
  `DTKE_KSTACK` and `DTKE_USTACK` of each kernel probe. Other consumers do
  not pay for the stacks.
* The kernel stack walk follows the frame pointers in the kernel stack of
  the CPU. It stops at the end of the aligned stack block.
* The user stack walk starts at the program counter of the saved user
  context, and follows the frame pointers of the process. Code without
  frame pointers gives fewer frames. The kernel reads each frame with
  `data_copy()`, which does not ask VM for a page: a frame that is not
  readable ends the walk, and the record gets the flag `DTKF_UFAULT`.
* Without a recorded user stack, `ustack()` of a `profile` probe has the
  program counter.

Probes that need the state of the process at the event (`fbt`, `pid`,
`sdt` in servers) need a different method: the kernel stops the process at
the probe until the driver has run the actions, or the kernel runs the DIF.
That decision comes with stage 4.

### T2. The DTrace driver and the kernel calls

`libdtrace` uses ioctl calls on `/dev/dtrace/dtrace` and on one device for
each provider.

Decision: a character driver, `dtrace`, gives `/dev/dtrace/dtrace`
(major 136) and accepts the NetBSD ioctl calls without changes to
`libdtrace`.

* Each open gives a new minor (a clone) with its own tracing state.
* The driver contains the framework (T1). An enable of a probe that uses a
  kernel probe turns the kernel probe on with `SYS_DTRACE` (`DTRACE_ENABLE`).
* `SYS_DTRACE` also gives the number of CPUs, the TSC frequency and the
  clock frequency (`DTRACE_INFO`), and copies the records of a CPU
  (`DTRACE_READ`).
* Only the driver can use `SYS_DTRACE` (its `system.conf.d` file). Only
  root can open `/dev/dtrace/dtrace` (mode 600).

### T3. Providers

| Provider | Probes | How |
|---|---|---|
| `ipc` | `send`, `receive`, `notify`, `kcall`, `kresult`. For `send` and `receive`: `arg0` the source endpoint, `arg1` the destination endpoint, `arg2` the message type, `arg3` the IPC call (`SEND`, `SENDREC`, `SENDA`, `NOTIFY`). For `kcall` and `kresult`: `arg0` the caller, `arg1` the kernel call number. For `kcall`, `arg2` and `arg3` are the first two 32-bit words of the message (for example the endpoint and the request of `SYS_VMCTL`); for `kresult`, `arg2` is the result. | Kernel probe records (T1). This is the MINIX form of the `syscall` provider: each system call is a message. The process of `receive` is the process that gets the message. A thread of a service with threads (VFS, PM, VM) has the endpoint of the service in `arg0` and `arg1`. |
| `sdt` | Static probes in servers and drivers, for example `proc:::exec-success` in PM and `vfs:::lookup` in VFS. | The `DTRACE_PROBE` macros make a 5-byte `nop`. The `dtrace` driver tells the kernel to write `int3` there when the probe is enabled. |
| `profile` | `profile-N` and `tick-N`. `arg1` is the program counter of the process that the tick stopped. | Kernel probe records of the clock interrupt (T1). `profile-N` fires on each CPU, `tick-N` on CPU 0. |
| `sched` | `on-cpu`, `off-cpu`, `enqueue`, `dequeue`. | `sdt` probes in the scheduler of the kernel. |
| `fbt` | Entry and return of the functions of the kernel and of the servers. | The kernel writes `int3` on the first instruction of the function, and emulates that instruction. |
| `pid`, USDT | Functions and static probes in user programs. | The `fasttrap` method, with the same `int3` path. |

The kernel writes the code of a process (for `sdt`, `fbt` and `pid` probes)
the same way that ptrace `T_SETINS` does. It removes the `int3` when the
probe is disabled or when the process exits.

### T4. CTF

The D compiler needs the types of the probe arguments.

Decision: build with `MKCTF=yes` for amd64: `ctfconvert` and `ctfmerge` add
CTF data to the kernel, the servers, the drivers and the libraries. The
`dtrace` driver gives the CTF data of a process to `libdtrace`.

### T5. The harness

* `mxh trace NODE SCRIPT` runs a D script on a node and keeps the output in
  `.mxh/results`.
* A suite can run a D script and check the result, for example that a test
  sends no unexpected messages to VM, or the number of IPC round trips of a
  call.
* Flight recorder: a node can start with a set of probes always enabled,
  for example `ipc:::send` and `sched:::off-cpu`, into a ring buffer.
  `mxh capture` saves the buffer with the memory of the node, and
  `mxh inspect` shows the last events before the stop. This helps with the
  captures of stuck nodes that AGENTS.md asks for.
* `mxh bench` uses DTrace aggregations to give the time of each part of an
  IPC round trip (D12, D13, D14).

## Sources

The NetBSD source tree has the CDDL DTrace code in `external/cddl/osnet`:
`libdtrace`, `libctf`, `libproc`, `dtrace(1)`, `ctfconvert`, `ctfmerge`
and the kernel framework. MINIX-CS has it, without the ZFS parts.

* Import `external/cddl/osnet` from NetBSD. Use the user-space parts
  without changes.
* Write the kernel part (T1), the `dtrace` driver (T2) and the providers
  (T3) for MINIX-CS. Take the DIF interpreter from the NetBSD kernel
  framework (`dtrace.c`), with the MINIX-CS interfaces for memory access and
  for the buffers.
* The CDDL license applies to the imported code and to the files that come
  from it.

## Status

* Stage 1: done for i386 and amd64 tools. `ctfconvert` and `ctfmerge` are
  in the tools; the i386 userland has `libctf`, `libdtrace`, `libproc`,
  `librtld_db` and `dtrace(1)`.
* Stages 2 and 3: the `profile` and `ipc` providers work on i386 and on
  amd64 (T1), with stacks at the event. The `sched` provider is not done.
* i386 comes first because amd64 nodes do not boot a disk userland yet.
* `/usr/lib/dtrace` has no `psinfo.d`. Its translator reads the NetBSD
  kernel `struct proc`, and the MINIX kernel has no such structure. Thus
  `curpsinfo` is not available. Use `execname` and `pid`.

## Order of work

1. Import `external/cddl/osnet`. Build `libctf`, `ctfconvert`, `ctfmerge`
   and `MKCTF=yes` for amd64. Test: `ctfdump` shows the types of the kernel
   and of PM.
2. Kernel part with one provider (`profile`), the `dtrace` driver and
   `SYS_DTRACE`. Test: `dtrace -n 'profile-97 { @[execname] = count(); }'`
   gives the processes that use the CPU.
3. `ipc` and `sched` providers. Test: a D script counts the messages of a
   `getpid()` loop and gets exactly two (the call and the reply) for each
   call.
4. `sdt` probes in PM, VFS and VM, and `DTRACE_PROBE` for drivers.
5. `fbt` for the kernel and the servers.
6. `pid` and USDT for user programs.
7. Harness: `mxh trace`, checks in suites, the flight recorder in captures,
   and DTrace aggregations in `mxh bench`.

Stages 1 to 3 give the most value for the harness and for the performance
work. They can start when amd64 nodes boot from disk (stage 10 of
`amd64.md`).

## Tests

* The `dtrace` suite (`harness/guest/dtrace`) runs on i386 nodes now, and
  on amd64 nodes when they boot from disk. Each stage adds its test above.
* A test enables and disables each provider 100 times while the `smoke`
  suite runs, and checks that no process changes its behaviour and that the
  kernel does not panic.
* A test runs a D script with a load from an address that is not mapped.
  The action must stop with an error, and the process and the kernel must
  continue.
* The `amd64-init` benchmark runs with no probes enabled, and with the `ipc`
  probes enabled. The round trip with disabled probes must be the same as
  without DTrace.
