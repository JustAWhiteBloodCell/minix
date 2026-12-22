# amd64 port

This document gives the design and the stages of the amd64 (x86_64) port of
MINIX-CS. The i386 port stays. Both ports build from the same tree.

## Goals

* A 64-bit kernel, servers, drivers and userland on QEMU (`qemu-system-x86_64`)
  with the harness.
* More than 4 GB of memory for each process and for the system.
* The same system call interface as i386, at the source level. Programs that
  build on i386 build on amd64 without changes.
* SMP from the start of stage 7, because the kernel threads need it.

These are not goals of the first version:

* 32-bit programs on the 64-bit kernel.

## Decisions

### D1. Message size

The `message` of i386 has 64 bytes: `m_source`, `m_type` and a payload of 56
bytes. On LP64, 136 of the 267 payload structures become larger, because
`vir_bytes`, `size_t`, `long` and pointers have 8 bytes. Nine structures are
larger than 56 bytes even without their padding (for example
`mess_lc_mib_sysctl` has 80 bytes, `mess_lc_vfs_mount` has 72 bytes).

Decision: the payload size is a constant of each architecture,
`MSG_PAYLOAD_SIZE`. It is 56 on i386 and earm (no change of the ABI), and 120
on amd64 (a message of 128 bytes, two cache lines).

* The message union gets a member `uint8_t m_payload[MSG_PAYLOAD_SIZE]`.
  `_ASSERT_MSG_SIZE(x)` changes to `sizeof(x) <= MSG_PAYLOAD_SIZE`.
* The `padding` arrays of the structures go away. The union sets the size.
  This is one mechanical change for all 267 structures. It is done and tested
  on i386 first (stage 1).
* The kernel copies `sizeof(message)` bytes. `copy_msg_from_user` and
  `copy_msg_to_user` use the constant.

The other choice was to keep 64 bytes on amd64 and to make the nine large
structures smaller. That needs a new design of `sysctl`, `mount`, the path
lookup and the generic `mess_1` to `mess_10`, and each new call must fit again.
A larger message costs little: a copy of 128 bytes is fast, and the kernel
copies the message once.

### D2. Boot

QEMU `-kernel` and GRUB load a multiboot1 kernel only as a 32-bit ELF image.

Decision: the kernel is an ELF64 image with a 32-bit entry stub. The build
converts the image to `elf32-i386` with `objcopy`, as Linux and Xen do. The
harness keeps `-kernel kernel -initrd mod01,...`.

* The stub (`head.S`, `.code32`) makes a page table that maps the first 4 GB
  of physical memory 1:1 and at the high kernel address, sets PAE, `EFER.LME`
  and `CR0.PG`, and jumps to 64-bit code.
* `pre_init` is 64-bit C that runs after the stub. The "unpaged" objects of
  i386 (C that runs before paging) go away on amd64.
* The kernel is at 16 MB of physical memory: a UEFI firmware can keep memory
  below 16 MB for itself.

The kernel starts from a BIOS and from UEFI. In both cases the boot loader
starts the 32-bit stub:

* A loader for BIOS, and QEMU, use Multiboot (version 1).
* GRUB for UEFI uses Multiboot2. It ends the boot services of the firmware,
  and gives the kernel data that Multiboot does not have: the address of the
  ACPI tables (RSDP), the EFI system table and the frame buffer.
  `pre_init` puts this data in `kinfo` (`acpi_rsdp`, `efi_systab`, `fb`).
* The kernel does not call the runtime services of the firmware.
* A computer with UEFI has no VGA text mode and no BIOS data. If
  `kinfo.efi_systab` is not 0, the TTY service keeps the text of the consoles
  in normal memory, and `fbcons.c` draws it on the frame buffer.
* The kernel has a map of the frame buffer in the last 2 GB of its direct map.
  After a panic it draws its messages there (`direct_fb.c`). The TTY service
  and the kernel draw characters with the same code (`kernel/fbtext.h`).
* The multiboot structures use `uint32_t` fields, not `vaddr_t` and
  `paddr_t`, so that their layout is the same on both architectures.

### D3. Kernel address space

* The kernel links at `0xffffffff80000000` (`-mcmodel=kernel`), with
  `-mno-red-zone` and without SSE.
* The kernel maps all physical memory at `0xffff800000000000` (the direct
  map). `memory.c` uses the direct map for copies between address spaces and
  for physical copies. The temporary 4 MB windows of i386 (`createpde`) go
  away.
* User space is the lower half: `0x0000000000001000` to
  `0x00007fffffffffff`.

### D4. System call entry

* IPC and kernel calls use `syscall` and `sysretq`, with `swapgs` and a
  per-CPU area. The `int` entry stays for the debugger and for tests.
* `sysenter` goes away on amd64: AMD processors do not allow it in 64-bit
  mode.
* The arguments go in registers, as in the System V ABI. The user-mapped IPC
  stubs (`usermapped_glo_ipc.S`) and `_ipc.S` of libc change.

### D5. Thread-local storage

On amd64, TLS uses `%fs` and `MSR_FS_BASE`. The kernel saves and restores
`FS_BASE` for each process and thread (`p_tls_base` already exists). The
GDT descriptor for TLS of i386 is not necessary. rtld and libc use the
variant II TLS of NetBSD amd64.

### D6. Page tables in VM

The VM server has a two-level page table (`pt_dir` and `pt_pt[]`). amd64 has
four levels.

Decision: amd64 has its own page table code in VM
(`minix/servers/vm/arch/x86_64/pagetable_x86_64.c`). i386 and earm keep
`pagetable.c`. A page table of a process is only its root (`pt_dir` and
`pt_dir_phys`). The code walks the four levels for each operation, and it
makes a table when the walk finds no table.

VM reaches the page table pages through a direct map of all physical memory
(the VM direct map). The kernel makes the VM direct map in PML4 slot 255
(`X86_64_VM_DMAP_BASE`) with the user bit, in the page table of VM only. VM
uses the page table that the kernel made for it as its own page table. Thus
VM needs no `pt_pt` arrays, no spare pages, no `findhole` and no
`pagedir_mappings`. Each new page table copies the kernel half of the PML4
(slots 256 to 511) and the kernel mappings.

The user address space of a process has these parts:

* below `X86_64_USER_DATATOP` (`0x00007F0000000000`): the program, the heap,
  the mappings and the stack (the stack is at the top);
* from `X86_64_KERNMAP_BASE` (`0x00007F4000000000`): the kernel mappings
  for users, for example the kernel information page and the IPC routines;
* from `X86_64_VM_DMAP_BASE` (`0x00007F8000000000`): the VM direct map, in
  VM only.

Thus the stack, the kernel information page and the IPC routines are above
4 GB. Message fields and variables that hold these addresses must have 64
bits. `SYS_VMCTL` uses `m_lsys_krn_sys_vmctl` with 64-bit fields on all
architectures.

### D7. Physical memory above 4 GB

MINIX uses physical memory up to `X86_64_PHYS_MEM_MAX` (64 GB). The
kernel maps all of it at the direct map, and VM at its own direct map,
with pages of 2 MB. The page directories for the first 4 GB are in the
kernel image; the kernel takes the others from free memory below 4 GB,
because the boot page table maps only the first 4 GB. The VM page bitmap
has a bit for each page below the limit; the loops of VM stop at the end
of RAM.

Many devices have 32-bit DMA addresses. `alloc_contig()` gives memory
below 4 GB (`MAP_LOWER4G`, VM `PAF_LOWER4GB`), so the buffers and the
descriptor rings of all drivers are below 4 GB. A driver that gives the
memory of a client (`sys_vumap`) to the device must give the full 64-bit
address, or refuse memory above 4 GB: `virtio` and `ahci` with 64-bit
addressing (`S64A`) give the full address; `at_wini` uses PIO for such a
buffer; `ahci` without `S64A` refuses it.

64-bit PCI BARs can be above 4 GB (QEMU puts them there when the guest
has more than about 3.5 GB). The PCI server keeps 64-bit BARs, and
`pci_get_bar()` gives `phys_bytes`. On i386 it refuses a BAR above 4 GB.

The `himem` suite checks memory above 4 GB on a node with 6 GB.

### D8. IPC data paths

IPC has three paths. Each size of data uses the path with the smallest
cost.

| Data | Path | Copies |
|---|---|---|
| Short messages (most system calls) | Registers on amd64 (D9); the message copy on i386 | 0 on amd64, 1 on i386 |
| Long messages (up to `MSG_PAYLOAD_SIZE`) | The kernel copies the message | 1 |
| Bulk I/O (`read`, `write`, file servers) | Grants and `sys_safecopy`: one copy between the two address spaces | 1 |
| Buffers that processes use many times (graphics, audio, network, shared memory) | Memory objects of VM: mapped once into each process; messages carry only a handle and an offset | 0 |

A change of the page tables for each message (a move of pages from the
sender to the receiver) is not a path. It needs a TLB shootdown on each CPU
that ran a thread of the sender, which costs more than a copy of a page.
Memory that two processes share is safe only for data that the receiver does
not check: the sender can change it after the check. A server copies the
data that it checks (paths, sizes, grant identifiers) out of shared memory.

Memory objects do not need amd64. They come before the amd64 kernel, on
i386, together with `CDEV_MMAP`, dma-buf descriptors and `memfd_create` (see
`drm.md`).

### D9. Short messages in registers (amd64)

On amd64, a short message goes in registers, as in L4. The kernel does not
read or write the message in the memory of the sender or the receiver.

* The `syscall` entry gives the kernel the registers of the caller. The IPC
  stub puts the endpoint, the call and a length in `rdi`, `rsi` and `rdx`,
  and the first words of the message in `r10`, `r8`, `r9`, `rbx`, `rbp`,
  `r12` to `r15` (up to 9 words of 8 bytes: `m_type` and 64 bytes of
  payload).
* If the receiver waits in `RECEIVE` or in the reply part of `SENDREC`,
  the kernel puts the words in the saved registers of the receiver, and the
  stub of the receiver writes them to its message buffer. If the receiver
  does not wait, the kernel writes the words to the message of the sender in
  the kernel (`p_sendmsg`), as for a long message.
* A message with a larger length, and all asynchronous messages (`SENDA`,
  `NOTIFY`), use the copy path.
* Direct process switch: when a `SENDREC` goes to a receiver that waits, the
  kernel runs the receiver on the CPU of the caller at once, with the rest of
  the time slice of the caller. The reply comes back the same way. The
  scheduler does not run in the round trip.

The harness IPC benchmarks (`mxh bench`) measure the round trip time of
`SENDREC` with the copy path and with the register path. The register path
stays only if it is faster. The libc stubs select the path from the length,
so the two paths stay compatible.

Measurement (stage 7, KVM, the init check of the `amd64-init` suite): one
`getpid` round trip to PM takes about 2680 cycles on amd64 (i386 on the same
host: about 3430). The kernel copies a message with the address space of
the process loaded, with 8 moves of 8 bytes. The two copies of a round trip
take about 40 cycles, less than 2 % of the round trip. The kernel also runs
the receiver at once: `pick_proc` takes the receiver, which has a higher
priority, and the user-mode scheduler does not run.

Decision: the register path is not made. It removes less than 2 % of the
round trip, and it adds a second path to each IPC stub and to the kernel.
The larger costs are the kernel entries and the two address space changes
of each round trip: each `%cr3` load flushes the TLB. See D10.

### D10. TLB tags (PCID)

With PCID, a `%cr3` load does not flush the TLB entries of other address
spaces. Then VM must tell the kernel when it removes or reduces a mapping
of a process that does not run, because the TLB can keep the old entry.
The same protocol gives the TLB shootdown for SMP (stage 9).

Decision: PCID comes with SMP in stage 9. Each process gets a tag. A
`VMCTL_FLUSHTLB` request names the process, and the kernel flushes the tag
of that process before the process runs again (on each CPU). The
`amd64-init` benchmark measures the change.

Status: waits for an Intel host. AMD processors do not have PCID, thus KVM
on the AMD development host cannot give it to a guest. The emulator of
QEMU (TCG) does not have PCID either. The work needs a test on an Intel
processor, for example the T480. On SMP, VM already tells the kernel about
each change of the page table of a process (`VMCTL_VMINHIBIT_SET` in
`pt_writemap()`): this request can make the tag of the address space
invalid on all CPUs.

### D11. Time without IPC (shared time page)

Status: done (x86, uniprocessor and SMP).

Without a time page, `clock_gettime()`, `gettimeofday()` and `time()`
send a message to PM. A round trip costs approximately 3000 cycles. Graphical programs read the
time very frequently: for example, the Qt event loop reads
`CLOCK_MONOTONIC` for each event and each timer. FreeBSD (the shared page)
and Linux (the vDSO) let a process read the time from a page that the
kernel maps into each process.

The kernel gives a time page (`struct minix_timepage` in
`<minix/type.h>`), with the other pages that it maps into each process.
`minix_kerninfo` has a pointer to the page and the flag
`MINIX_KIF_TIMEPAGE`. The format of the page is part of the user ABI and
has a version number.

* The boot CPU counts the uptime in ticks of a fixed number of TSC
  cycles (see the tickless idle in `harness/README.md`). Thus the TSC
  value at uptime 0 is fixed, and the page gives it with a multiplier
  from TSC cycles to nanoseconds. The kernel rounds the multiplier down:
  the time from the page is never more than the uptime of the next tick.
* The monotonic time starts at the boot time in seconds since the UNIX
  epoch, as in PM (`do_gettime()` and `wait_ticks()`). Thus a deadline
  that a process calculates from the page is correct for PM.
* The page gives the offsets of the monotonic time and of the real time
  from the time since the boot. The kernel changes them when the real
  time changes (`settime`) and when the boot time changes. It makes the
  sequence number odd before a change and even after it. libc reads the
  page with `rdtsc` and reads again if the sequence number changes.
* While `adjtime()` changes the speed of the real time, the real time of
  the page is not valid: each step of the adjustment changes the offset
  by a tick, and a process could see the real time go back. libc then
  asks PM for the real time.
* The page is valid if the TSC counts at a constant rate and the TSCs of
  the CPUs agree. The kernel accepts the invariant TSC bit of the CPU
  (CPUID 0x80000007, EDX bit 8), or the stable clock bit of KVM (CPUID
  0x40000001, EAX bit 24). The QEMU CPU model of the harness nodes has no
  invariant TSC bit, but KVM sets its stable clock bit. If the page is
  not valid, libc sends the message to PM.
* The kernel gets the TSC frequency at the boot without interrupts
  (`tsc_frequency()` in `arch_clock.c`). It uses the first source that
  is available: the kvmclock page of KVM, CPUID leaf 0x15 (on Skylake and
  Kaby Lake the crystal is 24 MHz when the leaf does not give it), or
  PIT channel 2 that it polls for 10 ms five times (it keeps the shortest
  result). Then it measures the clock of the local APIC timer against
  the TSC over 50 ms. A count of timer interrupts is not correct for this:
  when the host is busy, the interrupts of a virtual machine come late.
  The `clock` suite checks this.

The `timepage` check of the `apic` suite (`harness/guest/tools/
timepage.c`) shows that the page is valid, that its time agrees with the
time of PM, and that the monotonic time does not go back between
processes on all CPUs. On KVM, a call costs about 75 cycles; a call to PM
costs about 3000 cycles.

The clock ticks 1000 times each second, as in FreeBSD. A timer ends at a
tick, so a sleep of 1 ms takes about 2 ms (33 ms at 60 Hz). An idle CPU
does not take the ticks. The kernel counts the ticks in 64 bits, and the
servers calculate absolute times from the 64-bit values: the 32-bit
`clock_t` values wrap after 49.7 days at 1000 Hz.

### D12. Direct switch and an IPC fast path

Status: done. Steps 1 and 2 are in the kernel and the services. The
measurement of step 3 showed no gain, thus the kernel does not have a
direct switch.

A `SENDREC` to a server that waits in `RECEIVE` goes through the general
IPC code: the kernel puts the server in a run queue, and `pick_proc()`
selects the next process. The reply does the same. L4 kernels switch
directly from the caller to the server and back, without the scheduler,
on a short path for the frequent case. The round trip is then a few
hundred cycles.

Measurement before the change (amd64 SMP, KVM on an AMD Ryzen 7 7840U,
`harness/guest/tools/ipcround.c`): a `getpid` round trip to PM took 2970
cycles and 3 kernel entries. An `fcntl(F_GETFD)` round trip to VFS took
5630 cycles and 5 kernel entries. One kernel entry and exit (an IPC call
that the kernel refuses at once) takes 510 cycles. Of these, the kernel
runs 110 cycles with the big kernel lock; the rest is the entry, the
lock, the time accounting and the exit.

Decision: three steps.

1. **Reply and receive in one kernel call.** The IPC call `REPLYREC`
   sends a message without blocking, as `SENDNB`, and then receives from
   `ANY` into the same buffer, as `RECEIVE` (the reply-wait of L4). If
   the send fails, the call returns the error and does not receive. A
   server uses it through `sef_reply_receive_status()` of libsys. PM
   keeps the reply of a call until the receive of the next message. VFS
   keeps one reply: a second reply, or a blocking send to PM, sends the
   reply that waits first. All waits of the VFS threads end in the
   receive of the main thread, thus a reply does not wait for a long
   time. When a live update or a state transfer is in progress, libsys
   sends the reply before the receive, because the update can replace
   the process. A call then takes two kernel entries: the `SENDREC` of the
   caller and the `REPLYREC` of the server.
2. **No implicit use of the FPU in services.** The kernel switches the
   FPU state lazily: the first FPU or SSE instruction of a process after a
   process switch causes a trap, and the kernel saves and loads the FPU
   state. The compiler used the SSE registers to copy messages in the
   services. A program that also uses the SSE registers (the libc does)
   thus caused one or two traps on each call to such a service (VFS: two
   traps, about 1800 cycles each). The services and the libraries of
   `minix/lib` are compiled with `-mno-implicit-float` on x86_64. A
   service that calculates with floating point can still use the FPU.
3. **Direct switch.** A direct switch does not call `pick_proc()`, but
   MINIX keeps the running process in its run queue, thus `enqueue()` and
   `dequeue()` stay. The measurement below shows that `pick_proc()` and
   the IPC code are a small part of a round trip. Thus the kernel does
   not have a direct switch or a separate fast path.

Measurement of step 3: the kernel event trace (`sched`, `call`, `lock`)
of a `getpid` loop on one CPU, with temporary trace points in
`switch_to_user()`. The time stamps have a resolution of 33 cycles, and
each trace point costs about 33 cycles. The values are for one process
switch; a round trip has two.

| Part | Cycles |
|---|---|
| Kernel entry to the IPC code, with the lock | 33 |
| `mini_send()` and `mini_receive()`, with `enqueue()` and `dequeue()` | 150 to 200 |
| `pick_proc()` | less than 33 |
| `%cr3` load | 130 |
| Message copy to the receiver | 50 |
| `context_stop()` with the release of the lock | 100 |
| CR0.TS for the lazy FPU switch | 130 |
| Exit, user code of the process, next entry | 560 to 630 |

* The `%cr3` load flushes the TLB. Only PCID can remove this cost (D10).
  The host of the measurement has no PCID.
* The client of the measurement uses the FPU, thus each round trip sets
  CR0.TS for the server and clears it for the client. A per-CPU copy of
  the bit, which removes the reads of CR0, gave no measurable gain. The
  writes are necessary for a lazy FPU switch.
* The entry and the exit are the largest part: stage 5 (`SYSCALL` with a
  per-CPU area and `swapgs`, and the IPC in registers of D9) is for this
  part.

Result (same host, 1 CPU and 4 CPUs):

| Call | Before | After |
|---|---|---|
| `getpid` (PM) | 2970 cycles, 3 entries | 2530 cycles, 2 entries |
| `fcntl(F_GETFD)` (VFS) | 5630 cycles, 5 entries | 3290 cycles, 2 entries |

The `apic` suite checks that a call to PM and a call to VFS take two
kernel entries.

### D13. Concurrent calls to PM

Status: open.

PM is one thread. It receives one message at a time from one queue (the
caller queue of its endpoint in the kernel), and it waits for VM in calls
such as `vm_fork()`. Thus a short call, for example `getpid()` or a
signal mask change, waits behind each fork, exec and exit in progress.
L4 servers have a set of threads that wait on the same endpoint.

Decision: two steps.

1. Remove the frequent calls that need no PM state from the PM queue.
   D11 does this for the time calls (done). libc can keep the values that do not
   change in the process, for example the process ID after `fork()` and
   `exec()` (libc updates them in the child).
2. Give PM worker threads (the kernel threads of `kernel-threads.md`). A
   main thread receives the messages. A call that waits for VM or for
   VFS goes to a worker thread, and the main thread continues with the
   next message. PM gets a lock for each process slot and a lock for the
   process table. VFS already uses worker threads in this way; PM uses
   the same design.

A test must show that a short PM call is not blocked while a large
process forks: the time of the short call must not change.

Measurement (amd64 SMP, 4 CPUs, KVM, idle host): a process calls
`getppid()` for 2 s while another process with 64 MB to 512 MB of
memory forks and waits for its child again and again (about 11000 forks
each second). The longest call takes 0.15 ms (0.05 to 0.14 ms without
the forks). A call takes 8 to 14 us on average, against 0.9 us without
the forks: the calls wait for the fork, exit and wait calls in PM. With
other virtual machines on the host, the longest call takes 8 to 11 ms,
and one time 259 ms; the host then has less CPU time for the node, and
the measurement does not show the cause. Thus a short call does not wait
for a long time behind a fork on this host. The program is
`harness/guest/tools/pm_block.c`.

Step 2 has a different reason: the calls of many processes do not scale,
because one thread on one CPU handles them. `pm-threads.md` has the
measurements and the design.

### D14. Priority donation

Status: done.

A server runs with its own priority and its own quantum. When a client of
high priority calls a server, the server can wait behind processes of
lower priority, and the time that the server uses for the client counts
against the server, not against the client. With the scheduling contexts
of seL4 (MCS), a passive server runs on the scheduling context of its
caller: the priority and the time budget of the caller.

Decision: while a server does the work of a client, it runs with the
priority of the client if that priority is higher. The time that the
server uses counts against the quantum of the client.

* Each process has a base priority (`p_base_priority`), which SCHED or
  the boot image sets, and the priority that `pick_proc()` uses
  (`p_priority`). A donation (`struct donation`) gives the priority of
  one process to another process. Each process has a list of the
  donations that it gets (`p_donations`) and counts them for each
  priority (`p_donors`). It runs with the highest of its base priority and
  the priorities of its donations. Thus a server that handles more than
  one call (VFS, D13) runs with the highest priority of its clients.
* `SENDREC`: the caller gives its priority to the server (`p_call`). The
  donation starts when the kernel delivers or queues the message. It ends
  when a message ends the `SENDREC` of the caller (the reply, an
  asynchronous message or a notification).
* Asynchronous requests: VFS sends its requests to the file systems and
  to the drivers with `SENDA` and the flag `AMF_REQUEST`. The sender gives
  its priority to the receiver when it sends the request, also when the
  receiver cannot receive it yet: the receiver then gets the CPU to
  receive it. The donation ends when the receiver sends a message to the
  sender. The donation to a thread of a receive pool ends also when the
  thread waits for new work: a different thread can send the reply. There is one donation for each sender and receiver; the kernel
  takes it from a pool of `2 * (NR_TASKS + NR_PROCS)` donations. When the
  pool is empty, a request gives no priority.
* A process that uses all of its quantum waits for its scheduler: the
  kernel sends a message to SCHED for it (`notify_scheduler()`). The
  process gives its priority to SCHED until SCHED answers
  (`sched_proc()`).
* A server that calls another server gives its current priority, thus
  the donation goes on: a client calls VFS, VFS sends a request to MFS,
  MFS calls the disk driver.
* Time: `context_stop()` counts the CPU time of a process with donations
  against the quantum of the donor of the highest priority
  (`charged_proc()`), also when that donor does not have a higher
  priority than the process. If the donor also has donations, its donor
  pays, and so on. The time that the kernel uses for a kernel call or an
  IPC call (for example the copy of `SYS_SAFECOPY`) counts against the
  same process as the time of the caller. Thus a client that keeps
  servers busy uses its own quantum, and SCHED moves it to a lower queue
  as a busy process. A server that has donations from more than one
  client charges the client of the highest priority, which is not always
  the client of the current work.
* All donations of a process and to a process end when it stops
  (`clear_endpoint()`) and before a live update swaps the slots. A child
  of `fork()` has no donations.
* Limits: a request that the receiver does not answer keeps the donation
  until the receiver sends a message to the sender, for example a read of
  a terminal that waits for input. The CPU time of the process
  accounting (`times(2)`, `ITIMER_PROF`) stays with the server (see the
  roadmap).

Tests (`harness/guest/regress`). The `apic` suite starts the node with one
CPU for them: with more CPUs, the scheduler puts the busy processes on
other CPUs than the system processes. The `regress` suite also runs them.

| Test | Without the change | With the change |
|---|---|---|
| `prio_donate`: `getpid` from queue 0, with a sleep of 1 ms after each call, while busy processes in queue 1 use the CPU | longest call 400 to 800 ms | less than 0.1 ms |
| `prio_donate read`: `read` of a small file, the same way | 400 to 600 ms, without the request donation | less than 0.1 ms |
| `prio_charge`: busy processes in queue 1 while a process in queue 0 reads 1 MiB again and again | the busy processes get 10 % of the CPU, without the time accounting | 37 to 50 % |
| `prio_charge`: the same with the process in queue 5 (the queue of VFS and MFS) and the busy processes in queue 7 | 0 %, without the time of servers with their own priority | 29 to 39 % |

Without the donation to SCHED, a call takes 200 ms when the quantum of
the caller ends, because SCHED runs in queue 4. The donation adds about
50 cycles to a round trip (`getpid`: 2560 cycles).

## Stages

Each stage ends with tests that pass on a fresh node. Stages 1 and 2 do not
need a 64-bit kernel.

0. **Memory objects (i386).** VM memory objects, `CDEV_MMAP`, dma-buf
   descriptors, `memfd_create` and `shm_open` (D8, `drm.md`). Done: memory
   objects (`VM_MEMOBJ`, `minix/servers/vm/memobj.c`), shared anonymous
   memory, SHMFS on `/dev/shm`, `shm_open`, `memfd_create` and `CDEV_MMAP`
   (`cdr_mmap` of libchardriver). To do: dma-buf descriptors.
1. **Message payload size (i386).** `MSG_PAYLOAD_SIZE`, remove the padding
   arrays, change `_ASSERT_MSG_SIZE` and the message copies. The i386 ABI
   does not change: all suites must pass.
2. **Toolchain and headers.** Clang target `x86_64-elf64-minix`
   (`MinixTargetInfo<X86_64TargetInfo>`), `bsd.own.mk` (`elf64` triple,
   `MACHINE_GNU_PLATFORM`), `sys/arch/amd64/include` from NetBSD with the
   MINIX changes of `sys/arch/i386/include`, and
   `minix/include/arch/x86_64`. `./build.sh -m amd64 tools` must work, and
   libc must compile. Done: binutils (`elf_x86_64_minix`, patch
   `0011-x86_64-minix.patch`), clang (`x86_64-elf64-minix`),
   `sys/arch/amd64/include` from NetBSD 7.99.21 with the MINIX changes,
   `multiboot.h` with 32-bit fields (D2), `minix/include/arch/x86_64`, and
   `minix/include/arch/x86` for the PC headers of both architectures.
   `./build.sh -m amd64 tools` works, and the headers install. libc needs
   the MINIX architecture code of stage 3. `vm.h` (the page table
   constants) comes with stage 6.
3. **Userland libraries.** libc, libminc, libsys, csu and rtld for x86_64:
   `_ipc.S`, `__sigreturn.S`, `ucontext.S`, the TLS code of rtld, and the
   Makefile checks of `MACHINE_ARCH` (25 Makefiles). `distrib/sets` lists
   for `md.amd64`. Done: the MINIX libc layer for x86_64 (`_ipc.S` with
   the `int` entry and the register roles of i386, `ucontext.S`,
   `makecontext`, `__sigreturn.S`), TLS in libc, libminc, libsys and the
   other MINIX libraries, and LP64 fixes (exec stack frame, `ioctl`,
   `getdents`, format strings). The `lib` tree compiles with
   `nbmake-amd64`. The TLS code of rtld for x86_64 is in use: the
   `threads` suite checks TLS in dynamic programs and in shared objects on
   amd64. Stage 10 adds the set lists. libhgfs and libvassert (the VMware
   backdoor, 32-bit assembly) build only on i386: QEMU and KVM do not
   give the VMware shared folders, so the harness cannot test a port.
4. **Kernel boot.** The 32-bit stub, the long mode page table, the GDT, the
   IDT with 16-byte gates, the TSS, the serial console. The kernel prints its
   banner on QEMU and stops. Done: `minix/kernel/arch/x86_64`. The stub in
   `head.S` maps 0 to 4 GB with 2 MB pages and goes to long mode.
   `pg_utils.c` makes the direct map and the kernel map. `mpx.S` has the
   interrupt, exception, `int` and `syscall` entries, and the return with
   `iretq` and `sysretq`. `memory.c` copies between address spaces through
   the direct map, with a four-level `vm_lookup`. The FPU uses `fxsave` in
   the 64-bit format. The libraries that the kernel links (libminc, libsys,
   libexec, libtimers) compile with `-fPIC` on x86_64, because the kernel
   is in the top 2 GB. The `amd64-boot` suite boots the kernel with a boot
   check (`harness/guest/amd64/bootcheck.c`) as the VM module: kernel calls
   with `int` and `syscall`, clock interrupts in user mode, the first FPU
   use, and the shutdown pass. Stage 5 adds the per-CPU area of D4 and
   `swapgs`; stage 9 adds the APIC, ACPI, SMP, the watchdog and physical
   memory above 4 GB.
5. **Kernel traps and context switch.** `mpx.S`, `sconst.h`, the stack frame
   with `r8` to `r15`, `iretq`, `syscall` and `sysretq`, `apic_asm.S`, the
   timer. The kernel runs the boot processes until VM starts. Done: the
   per-CPU area (`x86_64_percpu`) and `swapgs` in the `syscall` entry. The
   entry uses `%gs` only between two `swapgs` instructions, with
   interrupts off, so the other kernel entries do not need `swapgs`. The
   entry changes no user register before it saves it: all registers are
   free for the arguments of D9. The boot check makes 10000 kernel calls
   with each entry and prints the cycles of one call (KVM: `int` about
   400, `syscall` about 260, with the message copy). Stage 9 has
   `apic_asm.S` and the APIC timer. The register path and the direct process switch of
   D9 come after stage 7: a `SENDREC` round trip needs two processes, and
   only VM runs before VM is ported. The benchmarks then decide if the path
   stays.
6. **Kernel memory.** The direct map, `vm_lookup` with four levels, the copy
   functions, `arch_do_vmctl`, `FS_BASE`. Done: the VM direct map
   (`pg_vmdirectmap`), `SYS_VMCTL` with 64-bit fields, `SYS_SETTLS`,
   `SYS_DEVIO`, `SYS_VDEVIO`, `SYS_SDEVIO` and `SYS_IOPENABLE` on x86_64.
7. **VM.** The page table code of D6 and the layout constants. The system
   boots to the shell on one CPU. Then the SMP trampoline with a long mode
   leg. Done: the page table code of D6, the boot modules and the boot RAM
   disk for x86_64. The system boots to the shell of the boot RAM disk on
   one CPU (there is no root file system for amd64 yet). LP64 fixes:
   messages with 64-bit addresses for `VM_PAGEFAULT`
   (`m_krn_vm_pagefault`), `VFS_PM_EXEC` (`m_pm_vfs_exec`) and its reply
   (`m_vfs_pm_exec_reply`), the secondary IPC result (`MINIX_KERNINFO`),
   `SYS_EXEC`, the grant address limit of the kernel, the kernel output
   of TTY, and ACPICA with `ACPI_MACHINE_WIDTH` 64. TTY writes the VGA
   memory with volatile 16-bit accesses: KVM cannot emulate SIMD
   instructions on device memory. Done: the SMP trampoline (see stage 9).
   The boot variable `arch` names the board family, not the
   instruction set: it is `i386` for all PC boards, also with the amd64
   kernel, because the boot scripts (`etc/usr/rc`, the `rc` of the boot
   RAM disk) start the PC drivers for it. A program that needs the
   instruction set uses `uname -m` (`amd64`) or `hw.machine_arch`
   (`x86_64`). The smoke suite checks these values.
8. **Signals, `fork`, `exec`, ptrace and core dumps.** `do_sigsend`,
   `do_sigreturn`, `do_mcontext`, `do_trace`, `coredump.c` with `Elf64`.
   The `smoke`, `regress`, `threads` and `posix` suites pass. Done: signal
   frames below the red zone with the arguments in registers, `sigreturn`
   with all registers and the FPU state, the FPU state in machine
   contexts, `T_SETUSER`, and core dumps with the x86_64 register note.
   The boot RAM disk of x86_64 has free space for core files. The init
   check tests each of these. On an amd64 node, `smoke`, `regress` and
   `threads` pass. Done for threads and TLS: program header tables after
   byte 512 in exec, the alignment of the static TLS block in libc and in
   the dynamic linker, the stack pointer and the argument register of a
   new thread, and the stack alignment of the code that ends a thread and
   of the lazy binding entry of the dynamic linker. Done for `posix`: the
   32-bit halves of `ex64lo()` and `ex64hi()`, the local buffer of the
   peek emulation of libfsdriver (`mmap` of a procfs file), and a memory
   reserve in VM for system processes (see below).

   **Memory reserve.** VM keeps a reserve of free pages (1/64 of the
   memory, from 1 MB to 16 MB). An allocation for a user process cannot
   use it; an allocation for a system process or for VM itself can. When a
   user process uses all other memory, the servers still get pages for
   their page faults. Without the reserve, VFS can die when it writes the
   core file of that process: its stack grows into a page that it did not
   use before.
9. **Drivers and large memory.** The drivers with `arch/i386` directories,
   memory above 4 GB (D7), SMP with PCID (D10), X11 and the `--x11`
   build. Done: X11. The amd64 build with `-x` compiles X11 with Clang
   13, and Xorg starts with the `vmware` driver and `startx`. The memory
   driver gives the I/O privilege to a process that opens `/dev/mem` on
   amd64 too (test: `devmem_io.c` in `regress`). Done: memory above 4 GB.
   The `himem`, `smoke`, `regress`,
   `threads` and `posix` suites pass on a node with 6 GB. Done: the APIC
   and ACPI on x86_64. The kernel uses its direct map for the local APIC,
   the I/O APIC and the ACPI tables, and `apic_asm.S` has the APIC
   entries. The trigger mode and the polarity of an ISA IRQ come from the
   interrupt source overrides of the MADT: a PCI interrupt link that uses
   an ISA IRQ is level triggered. The ACPI driver gets the PCI routing
   table (`_PRT`) in a buffer that ACPICA allocates. The harness nodes boot
   with the APIC and ACPI, and the `apic` suite checks the clock rate and
   the I/O APIC entries of the PCI interrupts. Done: SMP. `mxh build
   --arch amd64 --smp` builds the `latest-amd64-smp` snapshot. The
   trampoline (`x86_64/trampoline.S`) goes from real mode through 32-bit
   protected mode to long mode with the boot page table of `head.S`, which
   maps the trampoline 1:1. Each CPU sets its own SYSCALL MSRs and its
   `KERNEL_GS_BASE` (`cpu_init_syscall_msrs()`), and the kernel checks
   them before the CPU runs processes. The APs wait for the page table of
   VM in `arch_enable_paging()`. The shared SMP code (`i386/arch_smp.c`,
   `i386/apic.c`) reaches low physical memory through the direct map on
   x86_64. The `apic` suite checks that the kernel runs on each CPU of
   the node.

   **TLB with SMP.** When VM changes the page table of a process, the
   kernel stops each process that uses this page table (the process and
   its threads), also on other CPUs (`VMCTL_VMINHIBIT_SET`). Each CPU that
   has the page table loaded flushes its TLB before it returns to user
   mode (`tlb_flush_pending`). The `pt_writemap()` of x86_64 in VM
   brackets each change with `VMCTL_VMINHIBIT_SET` and
   `VMCTL_VMINHIBIT_CLEAR`. The `forktlb` check of the `threads` suite
   (3 CPUs or more) shows that a thread of the parent of `fork()` cannot
   write into the pages of the child. PCID (D10) can use the same
   protocol.

   **Stops with SMP.** An RTS flag that the kernel sets on one CPU does
   not interrupt the CPU that runs the process. Thus the kernel treats
   the current process of a CPU as running when it stops a process
   (`smp_schedule_stop_proc()`), and `T_STOP` of `ptrace(2)` makes the
   CPU leave the process (`smp_schedule_leave()`). The `tracestop` check
   of the `threads` suite shows this.

   A process can get a stop request from another CPU while the kernel
   does its FPU trap (`#NM`): the trap takes the big kernel lock in
   `context_stop()`, and does the requests of the other CPUs there. The
   trap handler then must not return to the process: it returns to
   `switch_to_user()`, which picks a process that can run. The `fpustop`
   check of the `threads` suite shows this. `save_fpu()` sends no IPI
   when the CPU of the process does not have the FPU state of the
   process.

   On an amd64 node with 4 CPUs, the `smoke`, `apic`, `dtrace`,
   `threads`, `regress` and `posix` suites pass.

   **Signals with SMP (posix test 79).** Each signal is a chain of
   messages between the signal senders, PM, VFS and the target process.
   With the IPC affinity of the kernel and less work under the big
   kernel lock, test 79 takes 112 s on 4 CPUs and 111 s on 2 CPUs. The
   SMP kernel on 1 CPU takes 72 s, the UP kernel 58 s. PM is the
   limit: on 2 or 4 CPUs it uses about 165 G TSC cycles, on 1 CPU about
   92 G cycles. A KTR trace of PM on CPU 0 shows the same kernel calls
   for each request and the same time in user mode for each call
   (0.2 us) as on 1 CPU, but CPU 0 is idle 22 % of the time and PM
   receives fewer requests each second. Fast wakes from halt (QEMU
   `-overcommit cpu-pm=on`) give 102 s: the halts are not the main
   cause. Concurrent calls to PM (D13) are the next step.

   **NMI watchdog.** With the boot option `watchdog=1`, a performance
   counter of the boot CPU sends an NMI for each second of CPU cycles, and
   the handler checks that the clock still ticks. The NMI gate uses its own
   stack (IST 1, the lower half of the stack area of each CPU), because an
   NMI can come in the first instructions of the `syscall` entry, before
   the entry changes to the kernel stack. The `apic` suite starts the node
   with `watchdog=1`, keeps the CPUs busy, and counts the NMIs that KVM
   injects.

   **Debug registers.** The breakpoint code of i386 (`breakpoints.c`) has
   no caller, so the x86_64 kernel does not build it. Hardware watchpoints
   for GDB need `PT_GETDBREGS` and `PT_SETDBREGS` in `ptrace(2)` and the
   debug registers in the state of each process.

   To do: PCID.
10. **Disk image and harness.** `mxh build --arch amd64` builds the
    release and a disk image, and keeps them as a snapshot
    (`latest-amd64`). `mxh up --build latest-amd64 NODE` starts an amd64
    node with `qemu-system-x86_64`. The image has no boot blocks and no
    boot monitor: QEMU loads the kernel and the modules with the multiboot
    loader. The `amd64-disk` suite boots the image from an IDE disk to the
    login prompt. Done: the set lists of amd64, string I/O kernel calls
    (`SYS_SDEVIO`) into a buffer above 4 GB, the PRD table of at_wini,
    the VM slab sizes and the state of `vfs_request`, the "no memory"
    value of the VM page allocator, the stack alignment of `setjmp`,
    `sigsetjmp` and `swapcontext`, and the 64-bit address of
    `VM_VFS_MMAP` for the dynamic linker.

## Tests

* Stage 1 runs all suites on i386. The ABI of programs does not change, but
  each message structure is checked with the new assertion.
* From stage 4, the harness boots the amd64 kernel with
  `qemu-system-x86_64`. A boot test reads the console:
  `mxh build --arch amd64`, then `mxh test --suite amd64-boot`.
* From stage 7, the `amd64-init` suite boots the real boot modules, with an
  init check (`harness/guest/amd64/initcheck.c`) as the init module. The
  init check finds addresses above 4 GB that a 32-bit field truncates: the
  kernel information page, the exec stack and `ps_strings`, page faults,
  console writes from the stack, and `fork`, `exec` and `wait`. It also
  tests signals, machine contexts, ptrace, core dumps and wait status
  (stage 8), and it measures the IPC round trip.
* From stage 8, all suites run on both architectures. The results must be
  the same.

## Effort

The survey of the tree gives about 20 to 30 engineer-weeks. The largest parts
are the kernel (stages 4 to 6), the page tables of VM (stage 7) and the
userland architecture layer (stages 3 and 8).
