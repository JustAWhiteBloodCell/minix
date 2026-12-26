# FreeBSD binary compatibility: design

This document tells how MINIX-CS can run FreeBSD/amd64 programs without
changes, as FreeBSD runs Linux programs ("the Linuxulator"). It is a design
and a plan of work. The section "Decisions" records the choices of the owner
of the project (2026-12-24). The section "Steps and estimate" gives the
state of the work.

## Goals

* A FreeBSD/amd64 program runs on MINIX-CS without a new compile: static
  programs, dynamic programs with the FreeBSD `ld-elf.so.1` and `libc.so.7`,
  and programs with threads.
* `pkg -r /compat/freebsd install NAME` installs FreeBSD packages from a
  FreeBSD repository, and the programs run. Thus MINIX-CS gets the FreeBSD
  package collection (approximately 36 000 packages, with Qt, LXQt and
  Firefox) without a port of each program.
* Native MINIX-CS programs keep their speed. The compatibility layer costs
  nothing for a process that does not use it.
* The layer obeys the design principles of `roadmap.md`: no server on a
  fixed CPU, and a system call runs on the CPU of the caller.

Targets: FreeBSD 14 and 15, amd64 only. FreeBSD keeps the system call ABI
stable in a major version, and its packages for a branch are built on the
oldest release of that branch. FreeBSD i386 programs and FreeBSD versions
before 12 (32-bit `ino_t`) are not goals.

## How FreeBSD runs Linux programs

The Linuxulator is the model. It has these parts:

| Part | Linuxulator | MINIX-CS equivalent (this design) |
|---|---|---|
| Brand | `elf_brand_list`: the kernel looks at `EI_OSABI` and the ELF note, and selects a `sysentvec` | VFS reads the note at `exec`, and sets an ABI number for the process |
| System call table | `sysentvec.sv_table`: one table for each ABI, in the kernel | A table in a shim in the address space of the process (see "The shim") |
| Structures and constants | `linux_*.c` converts `stat`, `errno`, signals, flags | The shim converts them |
| Signals | `linux_sendsig()` makes a Linux signal frame | The shim makes a FreeBSD signal frame |
| Files of the other system | `/compat/linux`, found first by the path lookup | `/compat/freebsd`, found first by VFS |
| `/proc`, `/sys` | `linprocfs`, `linsysfs` | FreeBSD has no `/proc` by default. `sysctl` gives the data (see "sysctl") |
| User libraries | The `linux_base` packages (Rocky Linux libraries) | The FreeBSD base packages (`FreeBSD-runtime`, `FreeBSD-clibs`) in `/compat/freebsd` |

The large difference: on FreeBSD, a system call is a function of the kernel.
On MINIX-CS, a system call is a message from the C library to a server (PM,
VFS, VM, MIB). Thus the translation cannot go in the kernel, which knows no
POSIX. It goes in user space, in front of the messages.

## Where the translation goes

Three places are possible.

| Place | Description | Result |
|---|---|---|
| A. A compatibility server | The kernel sends each FreeBSD system call as a message to a server `fbsd`. The server translates it and calls PM, VFS or VM | Rejected. Each call goes through one more server and two more context switches. A single server is a point where all FreeBSD processes wait, which is against principle 1 of `roadmap.md` |
| B. A replacement `libc.so.7` | We build a library with the name and the symbols of the FreeBSD C library, on top of the MINIX C library | Rejected. Static programs, Go programs and FreeBSD `libthr` make system calls directly, without libc. The symbol and structure ABI of the FreeBSD libc is very large (`FILE`, locales, `__error()`, symbol versions `FBSD_1.0` to `FBSD_1.8`). Each FreeBSD update can break it |
| C. A shim in the process | The kernel sends each FreeBSD system call back to a shim in the address space of the process. The shim translates it, and sends the MINIX messages itself | Selected |

With C, the translation runs on the CPU of the caller, in the thread of the
caller, with no server and no lock. The program uses the real FreeBSD
`ld-elf.so.1`, `libc.so.7` and `libthr.so.3`, without changes. All
programs, also static programs, take the same path.

## Branding and exec

### How a FreeBSD program is identified

A FreeBSD/amd64 program has:

* `EI_OSABI` = `ELFOSABI_FREEBSD` (9) in the ELF header.
* A `PT_NOTE` segment with the note `FreeBSD`, type `NT_FREEBSD_ABI_TAG`
  (1). The value is `__FreeBSD_version` of the build system (for example
  1500000).
* For dynamic programs, `PT_INTERP` = `/libexec/ld-elf.so.1`.

MINIX-CS programs have the note `Minix` (`packaging.md`). VFS reads the
note in `exec` (`minix/servers/vfs/exec.c`, with `libexec`) and selects the
ABI:

| Note | `EI_OSABI` | ABI |
|---|---|---|
| `Minix` | any | Native |
| `FreeBSD` | any | FreeBSD |
| none | `ELFOSABI_FREEBSD` | FreeBSD |
| none | other | Native (as today) |

A program with no brand stays native. Thus all programs that run today
keep their behavior.

### Steps of exec for a FreeBSD program

1. VFS finds the brand. For a dynamic program, VFS looks for the
   interpreter first in `/compat/freebsd` (`/compat/freebsd/libexec/ld-elf.so.1`).
2. VFS loads the program and the interpreter. For a dynamic program, VFS
   maps the program itself as the FreeBSD kernel does (a PIE program at
   `0x01021000`), and gives `AT_PHDR`, `AT_PHENT`, `AT_PHNUM`, `AT_ENTRY`
   and `AT_BASE`, not `AT_EXECFD`. With `AT_EXECFD`, `ld-elf.so.1` maps
   the program with `map_object()`, which keeps only the last `PT_NOTE`
   segment. The `NT_FREEBSD_NOINIT_TAG` note is in the first one, and
   without it `ld-elf.so.1` does not run the constructors (`init_array`) of
   the program: Qt programs, which have a second note, did not start their
   plugins. VFS does not map a program in the region of the shim.
3. VFS also maps the shim, `/usr/libexec/fbsdshim`, at `FBSD_SHIM_BASE`
   (`<minix/com.h>`), below the place of the dynamic linker. The shim is a
   static MINIX-CS image that is linked at this address. All of it must be
   in the aligned region of `FBSD_SHIM_SIZE` (2 MiB) that holds its entry.
   VFS opens the shim before the old image of the process goes away, so
   that a missing shim is an error of `exec`.
4. VFS maps one page below the stack: the FreeBSD "shared page". It holds
   the signal trampoline (`sigcode`) and the time data (see "Time"). FreeBSD
   uses the same layout.
5. VFS makes the FreeBSD stack and auxiliary vector. FreeBSD uses other
   `AT_*` numbers than NetBSD. The vector gives `AT_PAGESZ`, `AT_PHDR`,
   `AT_ENTRY`, `AT_BASE`, `AT_EXECPATH`, `AT_CANARY`, `AT_OSRELDATE`,
   `AT_NCPUS`, `AT_PAGESIZES`, `AT_TIMEKEEP`, `AT_PS_STRINGS`, `AT_HWCAP`
   and `AT_HWCAP2`. `AT_HWCAP2` must not show `FSGSBASE` (see "TLS").
6. At the start, `%rdi` points to `argc` on the stack. This is the FreeBSD
   amd64 entry convention.
7. VFS gives the entry of the shim to PM (`struct exec_info`), and PM
   gives it to the kernel in `sys_exec` (`p_seg.p_shim`). A process with a
   shim is a FreeBSD process. `fork` copies the value, a new thread gets the
   value of its process, and `exec` of a native program clears it.

Each `exec` selects the ABI again. Thus a FreeBSD program can start a
native program, and the opposite. FreeBSD `system()` starts `/bin/sh`: VFS
finds `/compat/freebsd/bin/sh` if it exists, and the MINIX-CS `/bin/sh` if
not. Both work.

A set-user-ID FreeBSD program is safe: VFS maps the shim, not the dynamic
linker, and no environment variable changes the shim.

## The system call path

### FreeBSD system call ABI on amd64

* `%rax` holds the call number. The arguments are in `%rdi`, `%rsi`,
  `%rdx`, `%r10`, `%r8` and `%r9`. Arguments 7 and 8 are on the stack.
* The `syscall` instruction. It writes the return address to `%rcx` and the
  flags to `%r11`.
* Result: in `%rax` (and `%rdx` for some calls). On an error, the carry
  flag is set and `%rax` holds the positive `errno`.
* Calls 0 (`syscall`) and 198 (`__syscall`) are indirect calls.

### The kernel part

Today the `syscall` entry (`ipc_entry_syscall` in
`minix/kernel/arch/x86_64/mpx.S`) reads `%edi` and accepts only
`IPCVEC_UM` and `KERVEC_UM`. A FreeBSD program puts its first argument in
`%rdi`. Thus the entry must test the ABI first:

1. If the process is native, the entry continues as today. The cost is one
   test of a field of the process, in a cache line that the entry already
   reads.
2. If the process is FreeBSD and `%rcx` (the return address) is in the
   aligned region of the shim, the call is a MINIX IPC or kernel call of
   the shim. The entry continues as today. The test is one `xor` and one
   shift.
3. Else the entry returns to user mode at the shim entry with `iretq`.
   `%rcx` and `%r11` keep the values that `syscall` gave (the return address
   and the flags), and all other registers keep the values of the program.

Step 3 changes no other process and takes no lock: not the big kernel lock,
and no lock of a CPU. It is an entry and an exit, approximately 100 to 200
ns. It must stay so: a later change must not add a lock to this path.

### The shim

The shim is a small static program (target: below 200 KiB of text). It
has no C library and no TLS of its own. It contains:

* The table of FreeBSD system calls. Each entry is one of: a translation
  to MINIX messages, a call of the MINIX library code (built into the shim),
  "return `ENOSYS`", or "return 0 and do nothing".
* The conversion of structures, flags and `errno` values.
* The signal code (see "Signals").

On entry, the shim:

1. Moves the stack pointer down by 128 bytes, below the red zone of the
   program.
2. Saves all registers of the program in `struct shim_frame` (`shim.h`).
3. Calls the handler of the call in `%rax`.
4. Writes the result to `%rax` and `%rdx`, and sets or clears the carry
   flag.
5. Restores the registers from the frame, also the stack pointer, and
   jumps to the return address with `popfq`. The return needs no kernel
   entry. Because the return takes all registers from the frame,
   `setcontext`, `swapcontext` and `sigreturn` change the frame, and the
   program continues in the new context.

Only the entry and the signal trampoline are in assembly (`entry.S`). The
kernel calls of the shim are C functions with a short `asm` statement
(`ipc.c`). The shim cannot use the IPC functions of the kernel page: the
kernel sends a `SYSCALL` back to the shim when its return address is
outside the region of the shim.

**Data of each thread.** The shim needs a small area for each thread, for
example to record a signal that came during a call. FreeBSD programs on
amd64 use `%fs` for TLS, and do not use `%gs`. The kernel thus sets the
user `GS_BASE` of each FreeBSD thread to the shim area of that thread. The
shim reads its area through `%gs`. The kernel already uses `swapgs` on each
entry, so this costs nothing more. FreeBSD `sysarch(AMD64_SET_GSBASE)`
returns `EINVAL` (see "What breaks").

**Fork.** The child gets a copy of the shim and its areas. The shim clears
the data of the threads that the child does not have.

## Structures and constants

MINIX-CS uses the NetBSD values and structures (`sys/sys/*.h`). FreeBSD and
NetBSD have the same origin, so many values are equal. But some important
values are different. Examples (MINIX-CS / FreeBSD):

| Item | MINIX-CS (NetBSD) | FreeBSD |
|---|---|---|
| `O_DIRECTORY` | `0x00200000` | `0x00020000` |
| `O_CLOEXEC` | `0x00400000` | `0x00100000` |
| `F_DUPFD_CLOEXEC` | 12 | 17 |
| `CLOCK_MONOTONIC` | 3 | 4 |
| `ECANCELED` | 87 | 85 |
| `ENOTSUP` | 86 | 45 (equal to `EOPNOTSUPP`) |
| `EVFILT_READ` | `0U` (`uint32_t`) | `-1` (`short`) |
| Signal 32 | `SIGPWR` | `SIGTHR` (used by `libthr`) |
| Real-time signals | none for programs (`SIGRTMIN` 33, kernel only) | 65 to 126 |
| `struct stat` | NetBSD order; `nlink_t` 32 bits, `mode_t` 32 bits | other order; `nlink_t` 64 bits, `mode_t` 16 bits, `st_bsdflags` |
| `struct dirent` | NetBSD | `d_off` (64 bits), other order |
| `struct kevent` | `filter` and `flags` 32 bits | `filter` and `flags` 16 bits; `ext[4]` |

The shim converts with tables. A wrong entry in a table makes a silent
error, thus each table has a test (see "Tests"). The tables come from the
FreeBSD headers. The harness can make them from the headers of a FreeBSD
base set and the MINIX-CS headers, and compare them with the tables in the
shim.

## System calls

FreeBSD 15 has approximately 400 system calls that are not obsolete. A
program needs only some of them. The work is in three groups.

**Group 1: a shell and the base commands (approximately 130 calls).**
`read`, `write`, `open`, `openat`, `close`, `fstat`, `fstatat`, `lseek`,
`getdirentries`, `mmap`, `munmap`, `mprotect`, `madvise`, `fork`, `vfork`,
`execve`, `wait4`, `exit`, `kill`, `sigaction`, `sigprocmask`,
`sigreturn`, `pipe2`, `dup`, `dup2`, `fcntl`, `ioctl` (terminal),
`getpid`, the user and group ID calls, `issetugid`, `__sysctl`,
`__sysctlbyname`, `clock_gettime`, `nanosleep`, `getrandom`, `uname`
(through `sysctl`), `sysarch` (`AMD64_SET_FSBASE`), the `*at` calls and
the other file calls. Most of them are one MINIX message with a
conversion. `posix_spawn` in FreeBSD 13 and later uses
`rfork(RFSPAWN)`, and uses `vfork` if `rfork` returns `EINVAL`. The shim
returns `EINVAL` until `RFSPAWN` exists.

**Group 2: daemons, interpreters, network programs (approximately 90
calls).** `thr_*`, `_umtx_op`, `kqueue` and `kevent`, `poll`, `ppoll`,
`select`, `pselect`, the socket calls with `sendmsg` and `recvmsg`
(`SCM_RIGHTS`, `SCM_CREDS`), `accept4`, `shm_open2`, `wait6`, `procctl`
(some operations), `cpuset_getaffinity`, `sigwait`, `sigtimedwait`,
`sigaltstack`, `getrlimit` and `setrlimit`, `utimensat`, `posix_fallocate`,
`fdatasync`, `copy_file_range`.

**Group 3: the desktop.** The DRM `ioctl` calls, `ioctl` of `evdev` and
sound, `sendfile`, `kinfo_proc` in `sysctl` (for `ps` and `top`), `aio_*`
(a part), `memfd_create` (a function of libc over `shm_open2`), `inotify`
of FreeBSD 15.

All other calls return `ENOSYS`, and the shim writes their numbers once to
the system log. This list tells what to do next.

Calls that return `ENOSYS` on purpose: `kldload` and the other module
calls, `jail_*`, `cap_enter` and the other Capsicum calls, `mac_*`,
`audit*`, `ktrace`, `acct`, `ptrace` (in the first version), `swapon`,
`mount` and `nmount`, `reboot`. The FreeBSD base commands accept `ENOSYS`
from `cap_enter` (`caph_enter()` in `libcapsicum`): they run without the
sandbox.

## Threads

FreeBSD `libthr` uses these calls:

| Call | MINIX-CS |
|---|---|
| `thr_new(param)` | A kernel thread (a new slot, `kernel-threads.md`), with the stack and the TLS base of `param`. The thread ID goes to `param->child_tid` and `param->parent_tid` |
| `thr_self`, `thr_exit`, `thr_kill`, `thr_kill2` | Calls of PM on the slot |
| `thr_suspend`, `thr_wake` | Waits of the kernel (see `_umtx_op`) |
| `thr_set_name` | The name of the slot |
| `_umtx_op` | Atomic operations in user space, and wait and wake in the kernel |
| `sysarch(AMD64_SET_FSBASE)` | `SYS_SETTLS` through PM |

**Thread IDs.** `libthr` writes the thread ID into the word of a mutex.
Thus a thread ID must be positive, below 2^31, and unique among the
threads that live. The shim gives each thread an ID from its endpoint. On
FreeBSD, thread IDs are above `PID_MAX`. Programs do not depend on this.

**`_umtx_op`.** It has approximately 25 operations: `WAIT`, `WAKE`,
`WAIT_UINT`, `WAIT_UINT_PRIVATE`, `WAKE_PRIVATE`, the mutex operations
(`MUTEX_LOCK`, `MUTEX_WAIT`, `MUTEX_WAKE2`), condition variables, read and
write locks, semaphores (`SEM2_WAIT`, `SEM2_WAKE`), `SHM`, and the robust
lists. All of them become two operations: "wait on this user address if it
holds this value, with a time limit" and "wake N waiters on this address".
For the private operations, the shim keeps a queue of waiters for each
address in the process, and the threads wait with the park and unpark
calls of the kernel (`minix/kernel/park.c`). No server takes part. The
shared operations (a mutex in shared memory of two processes) need a wait
on a physical address in the kernel; they come later. The shim does the
rest with atomic operations, as the FreeBSD kernel does. Priority inheritance (`UMUTEX_PRIO_INHERIT`) works
first as a normal mutex. The section "Open items" records this.

**Exec in a process with threads.** FreeBSD programs with threads call
`exec` (Firefox, Qt, Go programs). PM ends the other threads and does the
`exec` in the leader slot (`do_exec()` in `minix/servers/pm/exec.c`).

## Signals

The kernel and PM deliver MINIX signals as today. The shim makes the
FreeBSD view:

1. `sigaction` from the program: the shim records the FreeBSD action, and
   puts a MINIX handler of the shim on the MINIX signal.
2. A signal comes. The MINIX handler of the shim runs. If the thread was in
   the shim (in a call), the shim records the signal in the area of the
   thread. The MINIX call ends with `EINTR`, or ends normally. The shim
   then delivers the signal before it returns to the program. The FreeBSD
   context then shows the program at the end of the call, as FreeBSD does.
   With `SA_RESTART`, the shim restarts the call.
3. To deliver, the shim makes a FreeBSD signal frame (`struct sigframe`
   with `siginfo_t` and `ucontext_t` of FreeBSD, with the `xsave` area)
   on the stack of the program or on its `sigaltstack`. It converts the
   signal number, and jumps to the handler of the program. The return
   address is the `sigcode` in the shared page.
4. The `sigcode` calls `sigreturn` (call 417). The kernel sends this call
   to the shim, because the shared page is not in the region of the shim.
   The shim reads the FreeBSD context and returns to the program with
   those registers.

The first version (step 1) has no shared page from VFS. The shim maps
its own signal page, just below its region, at the first `sigaction`
with a handler, and copies the FreeBSD `sigcode` into it.
`shim_sighandler()` (`sys_signal.c` of `minix/compat/fbsdshim`) is the
MINIX handler. It makes the FreeBSD `struct sigframe` (with `siginfo_t`
and `ucontext_t`) below the MINIX signal frame, and starts the `sigcode`
with `%rsp` at that frame. The `sigcode` calls the handler of the program
and then `sigreturn`. A `ucontext_t` of the shim has the address of the
MINIX `sigcontext` in `mc_spare`: `sigreturn` copies the registers back
into it and calls `PM_SIGRETURN`. `kern.proc.sigtramp` gives the place of
the `sigcode`. The `xsave` area and the state of `sigaltstack` in the
`ucontext_t` come later.

The `sigcode` must have the same bytes as on FreeBSD. The unwinder of
`libgcc` and of LLVM finds signal frames from these bytes, or with
`sysctl kern.proc.sigtramp`. The shim gives that `sysctl` too. Without
this, C++ exceptions and stack traces stop at a signal frame.

Signal numbers: FreeBSD 1 to 31 are the same as MINIX-CS. `SIGTHR` (32) and
`SIGLIBRT` (33) are necessary for `libthr` and `librt`. MINIX-CS has 64
signals (`_NSIG`), thus the shim uses free MINIX numbers for them and for
the real-time signals. The real-time signals 65 to 126 of FreeBSD need more
MINIX signal numbers. Few programs use more than 8 of them. The first
version gives `SIGRTMIN` to `SIGRTMIN + 15`.

## TLS

FreeBSD amd64 uses TLS variant II with `%fs`, as MINIX-CS on amd64
(`amd64.md`, D5). `ld-elf.so.1` and `libthr` set the base with
`sysarch(AMD64_SET_FSBASE)`, or with the instruction `wrfsbase` if
`AT_HWCAP2` shows `FSGSBASE`. The kernel does not enable `CR4.FSGSBASE`,
thus the vector must not show it. `sysarch` goes to `SYS_SETTLS` through
PM. This occurs only at the start of a thread.

The sandbox of Firefox (wasm2c) puts the base of the memory of WebAssembly
in `%gs` with `sysarch(AMD64_SET_GSBASE)`. The kernel keeps a base of
`%gs` for each process (`p_seg.p_gs_base`) and writes it to `MSR_GS_BASE`
when the process runs. The kernel uses `%gs` only in the SYSCALL entry,
between two `swapgs` instructions. `SYS_SETTLS` and `PM_SETTLS` select the
base with `SETTLS_FS`, `SETTLS_GS` or `SETTLS_GET_GS`. `fork` copies the
base of `%gs`, `exec` clears it.

## ioctl

Each `ioctl` command goes through a table in the shim:

| Kind | Examples | Action |
|---|---|---|
| Equal | `FIONREAD`, `FIONBIO`, `TIOCGWINSZ`, `TIOCSWINSZ`, `TIOCGPGRP`, `TIOCSPGRP`, `TIOCSCTTY`, `TIOCGETA` | Send as it is |
| Converted | `TIOCSETA` and `TIOCGETA` (`CRTSCTS`: two bits on FreeBSD, one on MINIX), `FIODGNAME` (from `TIOCPTSNAME`, or a search of `/dev` for the device number), `TIOCPTMASTER` and `TIOCGPTN` (from `TIOCPTSNAME`), `SIOCGIFADDR`, `SIOCGIFCONF` | Convert the structure |
| DRM | `DRM_IOCTL_*` | Send as it is. FreeBSD drm-kmod and the MINIX-CS i915 service (`drm.md`) use the Linux numbers and structures |
| Not known | All others | Send as it is. The driver gives `ENOTTY` |

`struct termios`, `struct winsize`, the `c_cc` indexes, the flags of
`c_iflag`, `c_oflag` and `c_lflag`, and the speeds have the same values
(a test program compiled for each system compared them).

A command is equal only if a test shows it (see "Tests"). The number of a
command has its size and direction, which helps the test.

With the DRM `ioctl` calls equal, the FreeBSD Mesa and X.Org packages can
use the MINIX-CS i915 service. This is a large gain for the desktop.

## /dev

FreeBSD programs use other device names:

| FreeBSD | MINIX-CS |
|---|---|
| `/dev/null`, `/dev/zero`, `/dev/random`, `/dev/urandom`, `/dev/tty`, `/dev/console` | The same |
| `/dev/pts/N` | The same names (ptyfs). MINIX-CS makes the slave at `TIOCGRANTPT`; FreeBSD has it after `posix_openpt`, thus the shim does `TIOCGRANTPT` in `posix_openpt` |
| `/dev/dri/card0`, `/dev/dri/renderD128` | The same names (`drm.md`) |
| `/dev/ada0`, `/dev/da0`, `/dev/nda0` | Not given. Programs that use disks directly are not a goal |
| `/dev/fd/N` | `fdescfs` of FreeBSD; check what MINIX-CS gives |

devfs (`devfs.md`) can give a second directory with FreeBSD names for the
devices that are equal. VFS then finds it as `/compat/freebsd/dev`.

## sysctl

FreeBSD libc reads much data with `sysctl`. Since FreeBSD 13, libc uses
`__sysctlbyname` (names, not numbers). Older programs use `__sysctl` with
numbers, or the name-to-number call (`{0, 3}`).

The shim has a table of FreeBSD names. Each name has a source:

| Name | Source |
|---|---|
| `kern.ostype`, `kern.osrelease`, `kern.osreldate`, `kern.version` | Constants of the shim. The program sees `FreeBSD` and the release of its brand, as the Linuxulator shows `Linux` |
| `hw.ncpu`, `hw.pagesize`, `hw.pagesizes`, `kern.usrstack`, `kern.ps_strings` | The auxiliary vector. No message |
| `hw.physmem`, `hw.realmem`, `vm.overcommit`, `hw.machine`, `hw.model` | MIB of MINIX-CS (`minix/servers/mib`), or VM |
| `kern.arandom` | `getrandom` |
| `kern.proc.pathname` | `AT_EXECPATH` of the caller: without `/compat/freebsd`, with the links of the last component followed, and absolute (a relative path gets the working directory at the first system call). Firefox finds its directory with it |
| `kern.proc.args`, `kern.proc.pid`, `kern.proc.all` | PM and VFS. `struct kinfo_proc` of FreeBSD is large (1088 bytes). The first version fills the fields that `ps`, `top` and `pgrep` use |
| `kern.proc.sigtramp` | The address of `sigcode` |
| `user.localbase` | `/usr/local` |

A name that is not in the table gives `ENOENT`, as on FreeBSD.

## Time

FreeBSD libc reads the time without a system call, from the `vdso_timehands`
in the shared page (`AT_TIMEKEEP`). Without this page, libc makes the
system call `clock_gettime`. Qt, GLib and Firefox read the time very often.

The kernel already gives clock data to user space. The design: the kernel
updates a FreeBSD `vdso_timekeep` structure in the shared page with the TSC
values. Then `clock_gettime` and `gettimeofday` of FreeBSD programs need no
kernel entry and no server. This is the same work as a fast
`clock_gettime` for native programs, and can share the code.

## Files: /compat/freebsd

The FreeBSD libraries and programs go in `/compat/freebsd`, as the Linux
files go in `/compat/linux` on FreeBSD. VFS gives a FreeBSD process an
"alternative root": for a path that starts with `/`, VFS looks first in
`/compat/freebsd`, and then in `/`. VFS does this in the lookup
(`minix/servers/vfs/path.c`), on the worker thread of the call, with the
locks of a normal lookup. The shim does not change paths, because it does
not see symbolic links.

The first version (step 1) does the lookup in the shim
(`path_call()` in `sys_file.c`): for an absolute path, the shim sends the
request with `/compat/freebsd` before the path, and then, after `ENOENT`
or `ENOTDIR`, with the path. A call that makes a file (open with
`O_CREAT`, mkdir, mknod, link, symlink, the new name of rename) uses
`/compat/freebsd` before the path if the directory of the new file exists
there, as the Linux emulation of FreeBSD does; else it uses the path. A
relative path from a descriptor of the root directory is an absolute path:
`pkg -r` opens `/` and makes its files from it. The calls that change the
times and the owner of a file look up the path as open does.
`/compat/freebsd` is a symbolic link to `/usr/compat/freebsd`. The shim
looks up that real path, and each directory above it, only as it is:
`pkg -r` gets the real path with `realpath(3)` and makes each directory of
it.
`execve` of the shim and the interpreter lookup of VFS do the same. This
is not correct for an absolute symbolic link in `/compat/freebsd`: its
target is a MINIX path. The lookup in VFS replaces it.

A lookup that fails in `/compat/freebsd` costs a second lookup. The
alternative root has few files (the FreeBSD base libraries and the
packages), thus most failed lookups end in the first directory.

The files come from:

* The FreeBSD base packages (pkgbase): `FreeBSD-runtime`,
  `FreeBSD-clibs`, `FreeBSD-libthr`, `FreeBSD-rtld`, and others. Or the
  `base.txz` of a FreeBSD release.
* `pkg -r /compat/freebsd` with `ABI=FreeBSD:15:amd64`, from a FreeBSD
  repository. `pkg` is already the package tool of MINIX-CS
  (`packaging.md`). The same `pkg` program manages both roots.
* The package `freebsd-runtime` of MINIX-CS (`mxh build packages
  --with-freebsd`) has the run time files and the command `freebsd-pkg`:
  it gets FreeBSD `pkg` from `pkg.FreeBSD.org` at the first call, and runs
  it with `-r /compat/freebsd`, for example `freebsd-pkg install jq`.
  With `-r`, `pkg` does not run the triggers of packages (for example the
  MIME database and the icon caches); it keeps them in
  `$PKG_DBDIR/triggers`. Thus `freebsd-pkg` runs `pkg triggers` after
  each command.

The licences are BSD and others that allow this. The FreeBSD packages keep
their own licences.

## Servers without a fixed CPU

The principle: a system call runs the code of the server on the CPU of the
caller, and the servers run in parallel. These parts of the design depend
on it, or change it:

| Part | Effect |
|---|---|
| The translation (place C) | It runs in the thread of the caller, on its CPU. There is no compatibility server. This is the main reason for place C |
| The kernel redirect | No lock, no other process. It must stay so |
| `_umtx_op` | The waits use the park and unpark calls of the kernel, not PM. Through PM, all contention of all FreeBSD threads would go through one server, which is against principle 1 |
| `thr_new`, `fork`, signals | Calls of PM. They scale only with PM threads (`pm-threads.md`) |
| `sysctl` | MIB has one thread. The names that programs read often (`hw.ncpu`, `hw.pagesize`, `kern.osreldate`, `kern.usrstack`) come from the auxiliary vector, without a message |
| `getpid`, `getppid`, `getuid` | The shim keeps the values, and clears them at `fork` and at `setuid` |
| Time | The shared page, without a kernel entry (see "Time") |
| Path lookup | The alternative root runs in the VFS worker of the call. It needs the lookup in shared mode of the VFS lock (`lock-removal.md`) to scale |
| `cpuset_setaffinity` | MINIX-CS does not tie processes to CPUs. The shim records the mask and returns 0. `cpuset_getaffinity` gives all CPUs. SCHED can use the mask as a hint later |
| DRM, sound, sockets | The i915 service has threads. UDS and LWIP have one thread: a FreeBSD desktop has the same limits as a native desktop |

## What breaks

| Area | Result | Reason |
|---|---|---|
| Kernel modules, jails, Capsicum, MAC, audit | `ENOSYS` | Not in MINIX-CS. Capsicum could come later as a capability of VFS |
| `ptrace`, `truss`, `gdb`, `lldb`, `procstat -k` | Do not work in the first version | The FreeBSD `ptrace` requests and the register layout need a translation |
| DTrace of FreeBSD programs | No | MINIX-CS DTrace (`dtrace.md`) knows only native processes |
| `ifconfig`, `route`, `netstat` of FreeBSD 14 and later | Do not work | They use `netlink` sockets. Use the MINIX-CS commands |
| `camcontrol`, `pciconf`, `usbconfig`, `devctl`, `mount`, `fsck` | Do not work | They control hardware or file systems. Use the MINIX-CS commands |
| `zfs`, `zpool` of FreeBSD | Do not work | Unless the MINIX-CS ZFS port (`zfs.md`) keeps the FreeBSD `/dev/zfs` `ioctl` ABI. This is a choice of that port |
| Wine and others that set `GS_BASE` | Do not work | The shim uses `%gs` |
| Programs that need real-time signals above 16, or priority inheritance | Partial | See "Signals" and "Threads" |
| `aio_*` | Partial (group 3) | MINIX-CS has no kernel AIO. The shim can do it with threads |
| Programs that read `/proc` | Same as on FreeBSD without `procfs` | |
| FreeBSD i386 programs | No | amd64 only |
| Speed | Each FreeBSD system call costs one more kernel entry and exit (100 to 200 ns) and the conversion. A MINIX message costs approximately 1 to 2 µs. Thus calls are approximately 10 to 20 % slower than native calls. Time, `getpid` and the `sysctl` names above cost less than on native programs today | |

## Tests

* The harness suite `fbsd` (`harness/mxh/freebsd.py`). The harness
  downloads `base.txz` of FreeBSD 15.2 once to the build cache, and checks
  its SHA-256 sum (from the `MANIFEST` of the release). It compiles the
  programs of `harness/guest/fbsd` on the host with clang and lld in a
  container, static and dynamic, against the files of `base.txz`. It puts
  the dynamic linker, some libraries and some programs of `/bin` in
  `/compat/freebsd` of the node (a link to `/usr/compat/freebsd`). The
  package server of the project with the FreeBSD signature replaces the
  download from FreeBSD later (decision 5).
* Tests for each table: a FreeBSD program (built on the host with the
  FreeBSD sysroot and clang `--target=x86_64-unknown-freebsd15.0`) writes
  the FreeBSD values. A MINIX-CS program does the same operation, and the
  test compares.
* The FreeBSD test suite: FreeBSD gives `tests.txz` with the ATF tests of
  libc, libthr and the commands, and `kyua` runs them. These are FreeBSD
  programs. Thus they test the layer with the expectations of FreeBSD. The
  harness records which tests pass, and a check fails if a test that passed
  fails.
* Programs: FreeBSD `sh`, `ls`, `tar`, `find`, `make`, `pkg`, `python3`,
  `curl`, `bash`, then Qt and LXQt programs from packages.

## Steps and estimate

The estimate is for one agent that works only on this, with the harness.
It does not include the prerequisites.

| Step | Work | Result | Estimate |
|---|---|---|---|
| 0 | Brand in VFS, the shim entry in `sys_exec`, the kernel redirect, the shim with `read`, `write`, `getpid`, `exit` and the indirect call, the FreeBSD stack and vector | A static FreeBSD program runs (`fbsd_start` in the `regress` suite) | 2 weeks |
| 1 | `/compat/freebsd` in VFS, the shared page, group 1, the tables for `stat`, `dirent`, flags and `errno`, `sysctl` names, signals with the frame and `sigcode` | FreeBSD `ld-elf.so.1`, `sh`, `ls`, `tar`, `find` run; the libc ATF tests run | 4 weeks |
| 2 | Group 2: threads and `_umtx_op`, `kqueue`, sockets, `poll`, terminal `ioctl` calls | `pkg`, `python3`, `curl`, `bash` from FreeBSD packages; the libthr ATF tests | 5 weeks |
| 3 | Group 3: DRM `ioctl` calls, `evdev`, sound, `shm_open2`, `kinfo_proc`, the time page | Qt and LXQt from FreeBSD packages with X.Org | 5 to 8 weeks |
| 4 | `ptrace`, more real-time signals, priority inheritance, `aio` | Debuggers, more programs | Later |

Total for steps 0 to 3: approximately 16 to 19 weeks.

**State of step 1.** FreeBSD 15.2 `ld-elf.so.1`, `libc.so.7`, `sh`, `ls`,
`tar`, `find`, `grep`, `sed`, `awk`, `sort` and `xargs` run (the `fbsd`
suite). The private operations of `_umtx_op` and the thread calls of
group 2 are in step 1 also, because `libc.so.7` needs `libthr` for some
programs. Not done: the shared page of VFS (the shim
maps its own signal page), the lookup of `/compat/freebsd` in VFS (the
shim does it), the `xsave` area in `ucontext_t`.

**State of step 2.** The socket calls (with `SCM_RIGHTS`), `pdfork`,
`pdkill` and `pdgetpid`, the terminal calls (`posix_openpt`, `ptsname`,
`ttyname`, `termios`) and `kqueue` and `kevent` are done (the programs
`sock`, `tty` and `kq` in the `fbsd` suite). Casper runs, thus FreeBSD
`wc`, `head` and `tail` run. Two changes of MINIX-CS were necessary:
VFS lets a UNIX socket go over a UNIX socket in `SCM_RIGHTS`, and
`FIONREAD` has the NetBSD value and works on terminals, pipes and files.
`EVFILT_USER` is a filter of the kqueues of VFS (with the NetBSD number
8). `EVFILT_EMPTY` (NetBSD number 9, FreeBSD number -13) tells that the
send buffer of a socket is empty: VFS asks the socket driver with the
select operation `SDEV_OP_EMPTY`, and libsockevent asks the driver with
`sop_test_empty`. UDS has the test; a driver without it has no send
buffer. With `EV_CLEAR`, `EVFILT_WRITE` and `EVFILT_EMPTY` on a socket
report one time for each change: after a report, the event waits for a
send on the socket. Programs that use libinotify use these events.
Not done: `EVFILT_PROCDESC`, `NOTE_ABSTIME` timers, `NOTE_LOWAT`.

**SCM_CREDS.** A FreeBSD sender gives an `SCM_CREDS` chunk (its contents
do not matter) to send its credentials, and the receiver gets a `struct
cmsgcred`. GLib on FreeBSD has no other way to get the credentials of a
peer, so the `EXTERNAL` authentication of GDBus needs it. UDS puts the
credentials of the sender in a message when the sender gives an
`SCM_CREDS` chunk, and also when the receiver set `LOCAL_CREDS`. The
shim changes the chunk of FreeBSD to the `SCM_CREDS` chunk of MINIX-CS on
send, and the `struct sockcred` (with `sc_pid`) to a `struct cmsgcred` on
receive.

**The end of a connection.** `poll(2)` gives `POLLHUP` on a socket that
can neither receive nor send, for example when the peer has closed. A
kqueue gives `EV_EOF` on `EVFILT_READ` when the socket can receive no more
data, and on `EVFILT_WRITE` when it can send no more data. VFS asks the
socket driver for these states with the select operations
`SDEV_OP_HUP`, `SDEV_OP_RDHUP` and `SDEV_OP_WRHUP`, and libsockevent tests
them. The shim gives `POLLHUP` to FreeBSD programs as MINIX-CS libc does.

**inotify.** GIO of FreeBSD 15 does not use libinotify: it uses the
inotify of the kernel. The FreeBSD libc makes an inotify descriptor with
`__specialfd(SPECIALFD_INOTIFY)` and adds watches with the system calls
`inotify_add_watch_at` (593) and `inotify_rm_watch` (594). VFS has inotify
as a feature of MINIX-CS (`<sys/inotify.h>`, the call `VFS_INOTIFY`), with
the values of FreeBSD and Linux: the shim changes only the flags of
`__specialfd`. `read(2)`, `select(2)`, `poll(2)`, `kevent(2)` and
`FIONREAD` of the descriptor work as on FreeBSD. VFS knows the name of a
file only from the path of a call. Thus a watch of a directory gets the
events of an open file in it (`IN_MODIFY`, `IN_CLOSE_WRITE`) only if the
watch was there at the open, and `chmod(2)`, `truncate(2)` and `utimes(2)`
with a path give their events only to the watches of the file. The limits
are 64 descriptors, 1024 watches in all and 16 KiB of events for each
descriptor (`NR_INOTIFY`, `NR_IN_WATCHES` in `const.h` of VFS). The
programs `inotify` of the `regress` and `fbsd` suites check it.

**AVX in signal frames.** The MINIX sigcontext has only the FXSAVE part
of the FPU state. When the kernel lets processes use AVX, the shim saves
the rest of the XSAVE area (the header and the upper halves of the YMM
registers) with `XSAVE` when a handler starts, and the FreeBSD frame
points to it (`_MC_HASFPXSTATE`, `mc_xfpustate`, `mc_xfpustate_len`). At
`sigreturn`, the kernel loads the YMM part of the FPU image that it saved
last: usually the state at the signal, but the state of the handler if
the kernel saved the FPU state again while the handler ran. Thus a change
of `mc_xfpustate` in the handler has no effect, and a handler that uses
AVX can change the YMM upper halves of the interrupted code. The
program `avx` of the `fbsd` suite checks it; it skips its checks on a
node without AVX (use `--qemu-arg=-cpu --qemu-arg=host`).

More calls of group 2 are done (the program `calls` in the `fbsd`
suite): `pselect` and `ppoll` with a signal mask, `wait6`, `sigtimedwait`,
`sigwaitinfo` and `sigwait`, `setrlimit`, `getrusage`, `clock_getres`,
`flock`, `mknodat` and `mkfifo`, `chroot`, `close_range`,
`posix_fallocate`, `shm_open2` and `shm_unlink` (files in `/dev/shm`),
`msync`, `mlock` (a no-op), `pathconf`, `eaccess`, `getresuid` and
`getresgid`, and `FIONBIO`, `FIOASYNC`, `FIOCLEX` and `FIONCLEX` with
`fcntl`. Programs from the FreeBSD 15 packages run without a change:
`bash` 5.3, `jq` and `python3.11` (threads, `subprocess`, sockets,
`asyncio` with `kqueue`, `http.server`, `ctypes` and `multiprocessing`).
They need `libdl.so.1` of the base system, and the hints file of
`ld-elf.so.1` to find `/usr/local/lib`. The FreeBSD `ldconfig` runs on
the shim and makes the hints file:
`/compat/freebsd/sbin/ldconfig -elf /lib /usr/lib /usr/local/lib`.

FreeBSD `curl` fetches over HTTP and HTTPS, and FreeBSD `pkg` updates
its catalogue from `pkg.FreeBSD.org` (with the check of the signature)
and installs packages with `pkg -r /compat/freebsd install`. For this, the
shim has `__specialfd` (`eventfd`, with the `eventfd` driver of
MINIX-CS), the interface list of the routing `sysctl` (`getifaddrs`),
`CLOCK_SECOND` (`time(3)`), the `set*id` and `setgroups` calls, `rfork`
for `fork` and `posix_spawn`, and the lookup of `/compat/freebsd` for
`statfs` and for a relative path from a descriptor of `/`, and `procctl`
with `PROC_REAP_*` (`pkg` collects the processes of package scripts with
a reaper). PM keeps the reaper: the children of a process that exits go
to its reaper, not to INIT. The scripts of packages run with the FreeBSD
`sh`: the shim starts the interpreter of a script (`#!`) itself, with the
lookup in `/compat/freebsd` first. A script that uses FreeBSD base
programs needs them in `/compat/freebsd`, for example `service`,
`/etc/rc.subr` and `/etc/rc.d/ldconfig` (with `kenv`, which gives an
empty kernel environment). `pkg` needs a
`TMPDIR` with free space of two times the catalogue (`/usr/tmp` on a
node).

The FreeBSD libthr ATF tests (`tests.txz` of the release,
`/usr/tests/lib/libthr`) run with the shim: 60 of 70 test cases pass. For
them, the shim has the condition variables of `_umtx_op` (`CV_WAIT`,
`CV_SIGNAL`, `CV_BROADCAST`, for `pthread_barrier` and process-shared
conditions), `SIGTHR` (FreeBSD signal 32 is MINIX signal 32, ignored by
default), `__getcwd`, `pthread_sigqueue` (the `__SIGQUEUE_TID` form of
`sigqueue`), and the sysctl names `kern.vm_guest` and
`kern.sched.cpusetsize`. `sigqueue` gives its value to the `si_value` of
the handler: PM has `sigqueueinfo` for MINIX and the shim. PM keeps one
pending signal of each number, thus the value of a signal that is pending
already is lost.

The wait table of `_umtx_op` is in the process. A wait on an object that
other processes can share (`UMTX_OP_WAIT_UINT`, and a semaphore, a mutex,
a condition variable or a rwlock with `USYNC_PROCESS_SHARED`) uses the
calls
`WAITADDR` and `WAKEADDR` of the kernel instead (`minix/kernel/park.c`).
Their key is the physical address of the word, thus a wake-up from a
different process comes at once. The kernel does not tell how many
threads still wait: a wake-up of a shared mutex or semaphore wakes all
its waiters, and those that do not get it wait again. A shared condition
variable uses the spare word of `struct ucond` as a sequence number. A
shared rwlock wakes all its waiters at an unlock that frees it.

A process-shared mutex, condition variable or rwlock of `libthr` keeps its
data in a page that `UMTX_OP_SHM` gives. The shim makes the page a file in
`/dev/shm`. The name of the file has the key of the call `ADDRKEY` of the
kernel: a SipHash of the physical address of the object, thus all
processes that map the object find the same file, and the name does not
tell the physical address. The file has the mode 0600: only processes of
the same user share such an object. FreeBSD frees the page when the memory
of the object goes away. The shim removes a page file when no process uses
it: at each `UMTX_SHM_CREAT`, it removes the files whose only open file is
its own descriptor (`fcntl` `F_OPEN_FILES` of VFS). Each mapping of a file
keeps an open file in VM, thus a page that a process maps stays.

The FreeBSD libc ATF tests (`/usr/tests/lib/libc` of `tests.txz`) run
with the shim. For them, the shim and MINIX-CS have:
`getitimer` and `setitimer` with the 64-bit `tv_usec`, the remaining time
of `nanosleep`, `clock_nanosleep` with `TIMER_ABSTIME`, `getpriority` and
`setpriority`, `getfsstat` (`df`, `mount`), `kern.domainname`,
`sendfile`, the status of a child that continued (`WIFCONTINUED`),
datagram socket pairs (in UDS), `issetugid` after a `set*id` call (in
PM), and the UTF-8 locales in `/compat/freebsd`. When a program gives a
bad address that the shim reads or writes itself, the call gives
`EFAULT`: the MINIX action of `SIGSEGV` and `SIGBUS` is always the
handler of the shim. After a fault in the text of the shim, the handler
finds the frame of the call (`entry.S` puts a mark below it) and ends
the call with `EFAULT`; after a different fault, it starts the handler
of the program or does the default action.

Known differences that the libc tests show:

* A FreeBSD pipe is bidirectional; a MINIX pipe is not. `popen(3)` with
  the mode `"r+"` gives `EINVAL`.
* `stat("/usr")` finds `/compat/freebsd/usr` first, but a lookup
  relative to a descriptor of `/` (`fstatat`, as in `fts(3)`) finds the
  MINIX `/usr` when `/compat/freebsd` does not have the name.
* SysV message queues, `mincore`, `revoke`, `RLIMIT_FSIZE` and
  `RLIMIT_NPROC` are not in MINIX-CS. An exit status has 8 bits in
  `si_status`.

A process descriptor of the shim is a descriptor of `/dev/null` and an
entry in a table of the process. A process that gets the descriptor in
`SCM_RIGHTS` cannot use it with `pdkill` or `pdgetpid`. The close of the
descriptor does not end the process, because the shim cannot know if it
is the last reference. The child sends `SIGCHLD` and stays a zombie until
its parent reaps it or ends.

Prerequisites:

1. Park and unpark in the kernel (`minix/kernel/park.c`). Done.
2. `exec` in a process with more than one thread. Done.
3. PM threads (`pm-threads.md`) and lookups in shared mode in VFS
   (`lock-removal.md`). Needed for speed, not for correct operation.
4. A wait on a physical address in the kernel, for the shared `_umtx_op`
   operations (`WAITADDR`, `WAKEADDR` and `ADDRKEY`). Done.

## Relation to other work

* **NetBSD compatibility** (roadmap row). The same parts (brand, ABI field,
  kernel redirect, shim, alternative root) can run NetBSD programs with a
  different table. The NetBSD table is much smaller, because MINIX-CS uses
  the NetBSD structures. Thus the shim must have a table for each ABI, not
  FreeBSD code everywhere.
* **Packages** (`packaging.md`). `pkg` manages the native root and
  `/compat/freebsd`. A FreeBSD package that runs can be the start of a
  native port, or can replace one.
* **LXQt and Firefox.** With step 3, the FreeBSD packages of Qt, LXQt and
  Firefox can run before native ports exist. The gap list for Firefox
  (roadmap row) becomes a list of FreeBSD system calls that return
  `ENOSYS`.
* **Debian/MINIX-CS.** It needs a Linux ABI, not a FreeBSD ABI. The same
  parts can carry a Linux table later, as the Linuxulator does on FreeBSD.

## Decisions

The owner of the project selected these on 2026-12-24:

1. Place C: a shim in the process, not a server and not a replacement
   libc.
2. The programs see `kern.ostype` = `FreeBSD`, and `uname` gives `FreeBSD`,
   because programs select code from it.
3. FreeBSD 15 first. FreeBSD 14 only if a package needs it.
4. The common parts with the FreeBSD table first, because they give the
   packages for the desktop. The NetBSD table after.
5. The FreeBSD files come from a copy on the package server of the project
   (`packaging.md`). The harness checks the signature of FreeBSD at the
   download.

## Open items

* Priority inheritance and priority protection in `_umtx_op`.
* More than 16 real-time signals.
* `ptrace` and the FreeBSD core file format for FreeBSD processes.
* Capsicum as a capability of VFS (`cap_rights_limit` on descriptors).
* Check `struct sockaddr` and `struct ifreq` against FreeBSD.
* `LOCAL_CREDS` and `LOCAL_CREDS_PERSISTENT` of FreeBSD (`struct
  sockcred` and `struct sockcred2` with `SCM_CREDS2`).
* Process descriptors in VFS, so that a process descriptor can go to a
  different process and its last close ends the process.
* Collection of UNIX sockets that are in flight in a cycle: such sockets
  stay open until UDS closes them.
* `POLLRDHUP` of `poll(2)`. VFS and the socket drivers have the
  operation (`SDEV_OP_RDHUP`), but `poll` does not ask for it.
* `NOTE_LOWAT` of `EVFILT_READ` and `EVFILT_WRITE`. libinotify uses
  `EVFILT_WRITE` with `NOTE_LOWAT` to see the close of its inotify
  descriptor; without it, the worker thread stays after the close.

## References

* FreeBSD Handbook, "Linux Binary Compatibility".
* FreeBSD sources: `sys/kern/imgact_elf.c` (brands), `sys/sys/sysent.h`
  (`sysentvec`), `sys/amd64/amd64/exec_machdep.c` (signal frame, start
  registers), `sys/kern/syscalls.master`, `sys/kern/kern_umtx.c`,
  `sys/compat/linux/` (the Linuxulator), `lib/libthr/thread/`,
  `lib/libc/amd64/sys/` (`sysarch`, `__vdso_gettc`).
* `kernel-threads.md`, `pm-threads.md`, `service-threads.md`,
  `ipc-without-bkl.md`, `lock-removal.md`, `packaging.md`,
  `sel4-lessons.md`, `drm.md`, `devfs.md`, `zfs.md`.
