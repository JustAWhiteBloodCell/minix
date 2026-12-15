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

Decision: the kernel runs the DIF, in the context of the process where the
probe fires. All probes go through the same path:

1. The probe point traps into the kernel (`int3`, see T3).
2. The kernel finds the enabled actions for the probe, runs their DIF with
   the registers and the address space of the process, and writes the
   records into the buffer of the CPU.
3. The process continues.

The other choice is a DTrace server that gets a message at each probe. That
keeps the kernel smaller, but each probe then costs an IPC round trip
(approximately 2700 cycles, D9 in `amd64.md`), and a probe in the IPC path
itself cannot use IPC. DTrace must be cheap enough to leave on.

The kernel part is small and has a fixed size. It contains:

* the DIF interpreter, with safe loads: a fault in a DIF load sets an error
  flag;
* the table of enabled probes and actions (ECBs);
* a buffer for each CPU, and the aggregation buffers.

The parts that are not in the kernel:

* the D compiler (`libdtrace`);
* the provider tables and the probe names;
* CTF and symbol data;
* the code that reads the buffers.

All of these are in `libdtrace` or in a DTrace driver (T2). The kernel part
is to be approximately 3000 lines. The `amd64-init` benchmark must show that
a disabled probe adds no measurable cost.

### T2. The DTrace driver and the kernel calls

`libdtrace` uses ioctl calls on `/dev/dtrace/dtrace` and on one device for
each provider.

Decision: a character driver, `dtrace`, gives these devices and accepts the
NetBSD ioctl calls without changes to `libdtrace`.

* The driver keeps the provider tables and the probe IDs. It changes an
  ioctl that enables probes into a new kernel call, `SYS_DTRACE`, with the
  DIF and the ECBs.
* The driver reads the buffers of the kernel with `SYS_DTRACE` and copies
  them to `libdtrace`.
* Only the driver can use `SYS_DTRACE` (the privilege table of RS). Only
  root can open `/dev/dtrace/dtrace`.

### T3. Providers

| Provider | Probes | How |
|---|---|---|
| `ipc` | `send`, `receive`, `notify`, `senda`, with the source, the destination and the message type. | `sdt` probes in the IPC code of the kernel. This is the MINIX form of the `syscall` provider: each system call is a message. |
| `sdt` | Static probes in servers and drivers, for example `proc:::exec-success` in PM and `vfs:::lookup` in VFS. | The `DTRACE_PROBE` macros make a 5-byte `nop`. The `dtrace` driver tells the kernel to write `int3` there when the probe is enabled. |
| `profile` | `profile-N` and `tick-N`. | The clock interrupt of the kernel. |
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
and the kernel framework. The MINIX-CS tree does not have it yet.

* Import `external/cddl/osnet` from NetBSD. Use the user-space parts
  without changes.
* Write the kernel part (T1), the `dtrace` driver (T2) and the providers
  (T3) for MINIX-CS. Take the DIF interpreter from the NetBSD kernel
  framework (`dtrace.c`), with the MINIX-CS interfaces for memory access and
  for the buffers.
* The CDDL license applies to the imported code and to the files that come
  from it.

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

* The `dtrace` suite runs on amd64 nodes. Each stage adds its test above.
* A test enables and disables each provider 100 times while the `smoke`
  suite runs, and checks that no process changes its behaviour and that the
  kernel does not panic.
* A test runs a D script with a load from an address that is not mapped.
  The action must stop with an error, and the process and the kernel must
  continue.
* The `amd64-init` benchmark runs with no probes enabled, and with the `ipc`
  probes enabled. The round trip with disabled probes must be the same as
  without DTrace.
