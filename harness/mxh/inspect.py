"""Examine the memory of a capture (see capture.py) with the symbols of its build.

The guest memory dump holds physical memory. Each MINIX process has its own
page table, so this module walks the page table of a process (i386 32-bit
paging, or the 4-level paging of amd64) and writes an ELF core file of its
virtual address space. GDB reads the
core file together with the program file of the process, which has debug
information (see share/mk/minix.service.mk). The core file has the saved
registers of the process, so 'bt' shows where the process waits.

The process report reads the kernel process table and shows, for each
process, whether it waits to send or to receive, and from or to whom. A
cycle of processes that wait for each other is a deadlock.
"""

import json
import mmap
import os
import re
import struct
import subprocess
import tempfile
from pathlib import Path

from . import build, cache
from . import capture as capture_mod
from . import ktrace
from .config import Config, HarnessError

PT_LOAD = 1
PT_NOTE = 4
NT_PRSTATUS = 1
PAGE = 4096
BIG_PAGE = 4 * 2**20
USER_TOP = 0xF0000000  # MINIX i386 user space ends below the kernel
KERNEL_BASE_64 = 0xFFFF800000000000  # the amd64 kernel is in the upper half
PTE_PRESENT = 1 << 0
PTE_USER = 1 << 2
PTE_LARGE = 1 << 7
PTE_ADDR_64 = 0x000FFFFFFFFFF000
CR4_PSE = 1 << 4
CR4_PAE = 1 << 5
EFER_LMA = 1 << 10
# The kernel maps its IPC entry code for user processes at the start of this
# range (X86_64_KERNMAP_BASE in minix/include/arch/x86_64/include/vm.h).
KERNMAP_BASE_64 = 0x00007F4000000000
KERNMAP_SIZE_64 = 2 * 2**20

# i386 core file register order (user_regs_struct), with the names of the
# fields of the MINIX struct stackframe_s.
PRSTATUS_REGS = ["bx", "cx", "dx", "si", "di", "fp", "retreg", "ds", "es", "fs", "gs",
                 None, "pc", "cs", "psw", "sp", "ss"]

# x86_64 core file register order (user_regs_struct), with the names of the
# fields of the MINIX struct stackframe_s.
PRSTATUS_REGS_64 = ["r15", "r14", "r13", "r12", "fp", "bx", "r11", "r10", "r9", "r8",
                    "retreg", "cx", "dx", "si", "di", None, "pc", "cs", "psw", "sp",
                    "ss", None, None, None, None, None, None]


# --- Physical memory ----------------------------------------------------------

class PhysicalMemory:
    """Guest physical memory in an ELF file from QEMU dump-guest-memory."""

    def __init__(self, path: Path):
        self.file = open(path, "rb")
        self.map = mmap.mmap(self.file.fileno(), 0, access=mmap.ACCESS_READ)
        ident = self.map[:16]
        if ident[:4] != b"\x7fELF":
            raise HarnessError(f"{path} is not an ELF file")
        self.segments = []  # (physical address, size, file offset)
        if ident[4] == 2:
            phoff, = struct.unpack_from("<Q", self.map, 0x20)
            phentsize, phnum = struct.unpack_from("<HH", self.map, 0x36)
            for i in range(phnum):
                p_type, _, offset, _, paddr, filesz, _, _ = struct.unpack_from(
                    "<IIQQQQQQ", self.map, phoff + i * phentsize)
                if p_type == PT_LOAD:
                    self.segments.append((paddr, filesz, offset))
        else:
            phoff, = struct.unpack_from("<I", self.map, 0x1c)
            phentsize, phnum = struct.unpack_from("<HH", self.map, 0x2a)
            for i in range(phnum):
                p_type, offset, _, paddr, filesz, _, _, _ = struct.unpack_from(
                    "<IIIIIIII", self.map, phoff + i * phentsize)
                if p_type == PT_LOAD:
                    self.segments.append((paddr, filesz, offset))

    def read(self, paddr: int, size: int) -> bytes | None:
        """Read physical memory. Return None if a part is not in the dump."""
        out = b""
        while size > 0:
            for base, length, offset in self.segments:
                if base <= paddr < base + length:
                    n = min(size, base + length - paddr)
                    start = offset + paddr - base
                    out += self.map[start:start + n]
                    paddr += n
                    size -= n
                    break
            else:
                return None
        return out

    def clip(self, vaddr: int, paddr: int, size: int):
        """Yield the parts of a mapping (vaddr, paddr, size) that are in the dump."""
        for base, length, _ in sorted(self.segments):
            start, end = max(paddr, base), min(paddr + size, base + length)
            if start < end:
                yield vaddr + start - paddr, start, end - start

    def u32(self, paddr: int) -> int | None:
        data = self.read(paddr, 4)
        return None if data is None else struct.unpack("<I", data)[0]


def mappings(mem: PhysicalMemory, cr3: int, cr4: int, user: bool = False,
             long_mode: bool = False):
    """Yield (virtual, physical, size) for each present page.

    With user, yield only the pages that user mode can access: the memory
    of the process, and the kernel pages that the kernel maps for all
    processes (for example the IPC entry code).
    """
    if long_mode:
        yield from _mappings_64(mem, cr3, user)
        return
    if cr4 & CR4_PAE:
        raise HarnessError("the guest uses PAE paging without long mode; "
                           "this paging mode is not supported")
    directory = mem.read(cr3 & ~0xFFF, PAGE)
    if directory is None:
        raise HarnessError(f"the page directory at {cr3:#x} is not in the dump")
    for i, pde in enumerate(struct.unpack("<1024I", directory)):
        vbase = i << 22
        if not pde & PTE_PRESENT or (user and not pde & PTE_USER):
            continue
        if (cr4 & CR4_PSE) and (pde & 0x80):
            yield vbase, pde & 0xFFC00000, BIG_PAGE
            continue
        table = mem.read(pde & ~0xFFF, PAGE)
        if table is None:
            continue
        for j, pte in enumerate(struct.unpack("<1024I", table)):
            if pte & PTE_PRESENT and (pte & PTE_USER or not user):
                yield vbase | (j << 12), pte & ~0xFFF, PAGE


def _mappings_64(mem: PhysicalMemory, cr3: int, user: bool):
    """Walk the 4-level page table of long mode (4 KB, 2 MB and 1 GB pages)."""
    sizes = [2**39, 2**30, 2**21, 2**12]

    def walk(table_addr: int, level: int, vbase: int):
        table = mem.read(table_addr & PTE_ADDR_64, PAGE)
        if table is None:
            return
        for i, entry in enumerate(struct.unpack("<512Q", table)):
            if not entry & PTE_PRESENT or (user and not entry & PTE_USER):
                continue
            vaddr = vbase + i * sizes[level]
            if level == 0 and vaddr & (1 << 47):
                vaddr |= 0xFFFF000000000000  # canonical upper half
            if level == 3 or (level in (1, 2) and entry & PTE_LARGE):
                size = sizes[level]
                yield vaddr, entry & PTE_ADDR_64 & ~(size - 1), size
            elif level < 3:
                yield from walk(entry, level + 1, vaddr)

    if mem.read(cr3 & PTE_ADDR_64, PAGE) is None:
        raise HarnessError(f"the page table at {cr3:#x} is not in the dump")
    yield from walk(cr3, 0, 0)


def translate(mem: PhysicalMemory, cr3: int, cr4: int, vaddr: int) -> int | None:
    """Translate a virtual address with the page directory of 32-bit paging."""
    pde = mem.u32((cr3 & ~0xFFF) + 4 * (vaddr >> 22))
    if pde is None or not pde & PTE_PRESENT:
        return None
    if (cr4 & CR4_PSE) and (pde & PTE_LARGE):
        return (pde & 0xFFC00000) | (vaddr & 0x3FFFFF)
    pte = mem.u32((pde & ~0xFFF) + 4 * ((vaddr >> 12) & 0x3FF))
    if pte is None or not pte & PTE_PRESENT:
        return None
    return (pte & ~0xFFF) | (vaddr & 0xFFF)


def translate_64(mem: PhysicalMemory, cr3: int, vaddr: int) -> int | None:
    """Translate a virtual address with the 4-level page table of long mode."""
    table = cr3
    for level, shift in enumerate((39, 30, 21, 12)):
        data = mem.read((table & PTE_ADDR_64) + 8 * ((vaddr >> shift) & 0x1FF), 8)
        if data is None:
            return None
        entry, = struct.unpack("<Q", data)
        if not entry & PTE_PRESENT:
            return None
        if level == 3 or (level in (1, 2) and entry & PTE_LARGE):
            mask = (1 << shift) - 1
            return (entry & PTE_ADDR_64 & ~mask) | (vaddr & mask)
        table = entry
    return None


def unwind_ipc_stub(mem: PhysicalMemory, cr3: int, regs: dict) -> dict:
    """Give the registers of the caller of an IPC entry routine (amd64).

    The routines of usermapped_glo_ipc.S have no unwind information for
    GDB, but each one makes a frame with %rbp: the saved %rbp is at %rbp
    and the return address at %rbp + 8.
    """
    if not KERNMAP_BASE_64 <= regs.get("pc", 0) < KERNMAP_BASE_64 + KERNMAP_SIZE_64:
        return regs
    paddr = translate_64(mem, cr3, regs.get("fp", 0))
    data = mem.read(paddr, 16) if paddr is not None else None
    if data is None:
        return regs
    saved_fp, ret = struct.unpack("<QQ", data)
    return dict(regs, fp=saved_fp, pc=ret, sp=regs["fp"] + 16)


def runs(maps) -> list[tuple[int, int, int]]:
    """Join pages that are contiguous in virtual and physical memory."""
    out = []
    for vaddr, paddr, size in maps:
        if out and out[-1][0] + out[-1][2] == vaddr and out[-1][1] + out[-1][2] == paddr:
            out[-1] = (out[-1][0], out[-1][1], out[-1][2] + size)
        else:
            out.append((vaddr, paddr, size))
    return out


# --- Core files for GDB ---------------------------------------------------------

def _prstatus(registers: dict | None, pid: int, elf64: bool) -> bytes:
    names = PRSTATUS_REGS_64 if elf64 else PRSTATUS_REGS
    regs = [registers.get(name, 0) if (registers and name) else 0 for name in names]
    if elf64:
        # struct elf_prstatus of x86_64: signal info, pending and held
        # signals, pid fields and times (112 bytes), the registers, and
        # pr_fpvalid with padding.
        head = (struct.pack("<iiihhQQ4I", 0, 0, 0, 0, 0, 0, 0, pid, 0, 0, 0)
                + b"\0" * 64)
        return head + struct.pack("<27Q", *regs) + struct.pack("<Q", 0)
    # struct elf_prstatus of i386: signal info, pid fields and times (72
    # bytes), the registers, and pr_fpvalid.
    head = struct.pack("<iiihhII4I", 0, 0, 0, 0, 0, 0, 0, pid, 0, 0, 0) + b"\0" * 32
    return head + struct.pack("<17I", *[r & 0xFFFFFFFF for r in regs]) + struct.pack("<I", 0)


def _note(name: bytes, kind: int, desc: bytes) -> bytes:
    name += b"\0"
    pad = lambda b: b + b"\0" * (-len(b) % 4)
    return struct.pack("<III", len(name), len(desc), kind) + pad(name) + pad(desc)


def write_core(mem: PhysicalMemory, segments: list[tuple[int, int, int]], path: Path,
               registers: dict | None = None, pid: int = 1, elf64: bool = False) -> None:
    """Write an ELF core file with the virtual memory segments (vaddr, paddr, size).

    The core file is i386 ELF32, or x86_64 ELF64 with elf64. The file gets
    its name only when it is complete, so that a failure leaves no core file
    for the next call to use.
    """
    segments = [part for s in segments for part in mem.clip(*s)]
    note = _note(b"CORE", NT_PRSTATUS, _prstatus(registers, pid, elf64))
    phnum = 1 + len(segments)
    ehsize, phentsize = (64, 56) if elf64 else (52, 32)
    offset = ehsize + phentsize * phnum
    note_offset = offset
    offset += len(note)
    offset += -offset % PAGE
    partial = path.with_name(path.name + ".part")
    with open(partial, "wb") as out:
        if elf64:
            ident = b"\x7fELF\x02\x01\x01" + b"\0" * 9
            out.write(struct.pack("<16sHHIQQQIHHHHHH", ident, 4, 62, 1, 0, ehsize, 0, 0,
                                  ehsize, phentsize, phnum, 0, 0, 0))
            out.write(struct.pack("<IIQQQQQQ", PT_NOTE, 0, note_offset, 0, 0,
                                  len(note), 0, 0))
        else:
            ident = b"\x7fELF\x01\x01\x01" + b"\0" * 9
            out.write(struct.pack("<16sHHIIIIIHHHHHH", ident, 4, 3, 1, 0, ehsize, 0, 0,
                                  ehsize, phentsize, phnum, 0, 0, 0))
            out.write(struct.pack("<IIIIIIII", PT_NOTE, note_offset, 0, 0, len(note),
                                  0, 0, 0))
        data_offset = offset
        for vaddr, _, size in segments:
            if elf64:
                out.write(struct.pack("<IIQQQQQQ", PT_LOAD, 7, data_offset, vaddr, 0,
                                      size, size, PAGE))
            else:
                out.write(struct.pack("<IIIIIIII", PT_LOAD, data_offset, vaddr, 0,
                                      size, size, 7, PAGE))
            data_offset += size
        out.write(note)
        out.seek(offset)
        for _, paddr, size in segments:
            out.write(mem.read(paddr, size))
    partial.rename(path)


# --- The capture ------------------------------------------------------------------

def parse_registers(text: str) -> list[dict]:
    """Parse 'info registers -a' into one dict for each CPU."""
    cpus = []
    for block in re.split(r"\nCPU#\d+\n|^CPU#\d+\n", text):
        values = dict((k.lower(), int(v, 16)) for k, v in
                      re.findall(r"\b(E[A-Z]{2}|R[A-Z0-9]{1,2}|CR[0-4]|EFER)\s*="
                                 r"([0-9a-fA-F]+)", block))
        if "cr3" in values:
            cpus.append(values)
    if not cpus:
        raise HarnessError("no CPU registers in the capture")
    return cpus


class Capture:
    def __init__(self, cfg: Config, path: Path):
        self.cfg = cfg
        self.path = path
        self.info = capture_mod.manifest(path)
        self.snapshot = build.resolve(cfg, self.info["build"])
        self.mem = PhysicalMemory(path / capture_mod.MEMORY)
        self.cpus = parse_registers((path / capture_mod.REGISTERS).read_text())
        self.cr3 = self.cpus[0]["cr3"]
        self.cr4 = self.cpus[0]["cr4"]
        self.long_mode = bool(self.cpus[0].get("efer", 0) & EFER_LMA)
        self.work = path / "inspect"
        self.work.mkdir(exist_ok=True)
        self._procs = None

    # Program files with symbols.

    def kernel_file(self) -> Path:
        return self.snapshot / "kernel"

    def destdir(self) -> Path | None:
        """Return the installed tree of the latest build of the architecture.

        The snapshot keeps only the kernel and the services. For user
        programs and shared libraries, the inspector uses the DESTDIR of the
        build. It has the files of the capture only if no build came after
        the build of the capture.
        """
        manifest = build.manifest(self.snapshot)
        arch = manifest.get("arch", "i386")
        path = build.obj_dir(self.cfg, arch, manifest.get("smp", False)) / f"destdir.{arch}"
        return path if path.is_dir() else None

    def program_file(self, name: str) -> Path | None:
        """Return the program file of a process name, from the build snapshot
        or else from the DESTDIR of the build."""
        if name == "kernel":
            return self.kernel_file()
        name = name.removesuffix("*F")  # the kernel marks some names
        for module in self.snapshot.glob("mod*_*"):
            if module.name.split("_", 1)[1] == name:
                return module
        service = self.snapshot / "service" / name
        if service.is_file():
            return service
        destdir = self.destdir()
        if destdir is None:
            return None
        for directory in PROGRAM_DIRS:
            path = destdir / directory / name
            if path.is_file():
                return path
        return None

    # Address spaces.

    def kernel_core(self) -> Path:
        """Write a core file of the kernel address space (once)."""
        core = self.work / "kernel.core"
        if not core.is_file():
            top = KERNEL_BASE_64 if self.long_mode else USER_TOP
            maps = runs(m for m in mappings(self.mem, self.cr3, self.cr4,
                                            long_mode=self.long_mode) if m[0] >= top)
            write_core(self.mem, maps, core, registers=None, pid=1, elf64=self.long_mode)
        return core

    def process_core(self, proc: dict) -> Path:
        """Write a core file of the user address space of a process."""
        core = self.work / f"{proc['name']}.{proc['endpoint']}.core"
        if not core.is_file():
            maps = runs(mappings(self.mem, proc["cr3"], self.cr4, user=True,
                                 long_mode=self.long_mode))
            # GDB needs a positive process ID; endpoints can be 0 or negative.
            regs = proc["regs"]
            if self.long_mode:
                regs = unwind_ipc_stub(self.mem, proc["cr3"], regs)
            write_core(self.mem, maps, core, registers=regs,
                       pid=abs(proc["endpoint"]) + 1, elf64=self.long_mode)
        return core

    # The kernel process table.

    def processes(self) -> list[dict]:
        if self._procs is None:
            if b".debug_info" not in self.kernel_file().read_bytes():
                raise HarnessError(f"the kernel of build {self.info['build']} has no debug "
                                   "information; make a new build and capture again "
                                   "(you can still use 'mxh inspect CAPTURE kernel')")
            out = run_gdb(self.kernel_file(), self.kernel_core(),
                          python=PROC_TABLE_SCRIPT)
            match = re.search(r"^MXHJSON(.*)$", out, re.M)
            if not match:
                raise HarnessError(f"GDB did not read the process table:\n{out}")
            self._procs = [p for p in json.loads(match.group(1))
                           if not p["rts"] & RTS_FLAGS["RTS_SLOT_FREE"]]
        return self._procs

    def ktrace(self) -> tuple[list["ktrace.Event"], int]:
        """Read the kernel event trace: the events and the TSC ticks of 1 ms."""
        out = run_gdb(self.kernel_file(), self.kernel_core(), python=KTRACE_SCRIPT)
        match = re.search(r"^MXHJSON(.*)$", out, re.M)
        if not match:
            raise HarnessError(f"GDB did not read the event trace:\n{out}")
        data = json.loads(match.group(1))
        rings = [bytes.fromhex(r) for r in data["rings"]]
        return ktrace.decode(rings, data["counts"]), data["tsc_per_ms"]

    def timeline(self, last: int = 100, cpu: int | None = None,
                 match: str | None = None) -> str:
        events, tsc_per_ms = self.ktrace()
        names = {p["endpoint"]: p["name"] for p in self.processes()}
        names.update({-5: "asyncm", -4: "idle", -3: "clock", -2: "system", -1: "kernel"})
        names.update({e: n.lower() for e, n in SPECIAL_ENDPOINTS.items()})
        who = lambda ep: f"{names[ep]}({ep})" if ep in names else str(ep)
        return ktrace.timeline(events, tsc_per_ms, who, last=last, cpu=cpu, match=match)

    def find(self, name: str) -> dict:
        matches = [p for p in self.processes()
                   if p["name"] == name or str(p["endpoint"]) == name]
        if not matches:
            raise HarnessError(f"no process '{name}' in the capture; see 'mxh inspect'")
        if len(matches) > 1:
            raise HarnessError(f"more than one process '{name}': use an endpoint: "
                               + ", ".join(str(p["endpoint"]) for p in matches))
        return matches[0]


# The directories of DESTDIR where the inspector looks for user programs.
PROGRAM_DIRS = ["bin", "sbin", "usr/bin", "usr/sbin", "usr/libexec",
                "usr/tests/minix-posix", "service"]


PROC_TABLE_SCRIPT = r"""
import gdb, json
table = gdb.parse_and_eval("proc")
first, last = table.type.range()
out = []
for i in range(first, last + 1):
    p = table[i]
    regs = {}
    frame = p["p_reg"]
    for field in frame.type.fields():
        regs[field.name] = int(frame[field.name])
    name = bytes(int(c) & 0xff for c in [p["p_name"][k] for k in range(p["p_name"].type.range()[1] + 1)])
    out.append({
        "nr": int(p["p_nr"]), "endpoint": int(p["p_endpoint"]),
        "name": name.split(b"\0")[0].decode("latin-1"),
        "rts": int(p["p_rts_flags"]), "misc": int(p["p_misc_flags"]),
        "sendto": int(p["p_sendto_e"]), "getfrom": int(p["p_getfrom_e"]),
        "cr3": int(p["p_seg"]["p_cr3"]), "regs": regs,
        "ipc_seq": int(p["p_ipc_seq"]),
    })
print("MXHJSON" + json.dumps(out))
"""


KTRACE_SCRIPT = r"""
import gdb, json
inf = gdb.selected_inferior()
ring = gdb.parse_and_eval("ktr_ring")
# Read the counts of all rings of the array, not only of ncpus: a panic takes
# the other CPUs down and makes ncpus 1, but their events tell what happened.
# The index of a ring is its CPU, thus drop only the CPUs after the last ring
# with events.
counts = [int(gdb.parse_and_eval("ktr_next[%d]" % c))
          for c in range(ring.type.range()[1] + 1)]
while len(counts) > 1 and counts[-1] == 0:
    counts.pop()
ncpus = len(counts)
size = ring[0].type.sizeof
rings = [bytes(inf.read_memory(int(ring[c].address), size)).hex() for c in range(ncpus)]
print("MXHJSON" + json.dumps({"rings": rings, "counts": counts,
                              "tsc_per_ms": int(gdb.parse_and_eval("tsc_per_ms[0]"))}))
"""


def run_gdb(program: Path | None, core: Path, commands: list[str] | None = None,
            python: str | None = None, interactive: bool = False,
            sysroot: Path | None = None) -> str:
    """Run GDB on a core file. Return the output, or run it on the terminal.

    With sysroot, GDB loads the shared libraries of a dynamic program from
    that tree.
    """
    args = ["gdb", "-nx", "-q", "-ex", "set pagination off", "-ex", "set confirm off",
            "-ex", f"set substitute-path {cache.DEBUG_SOURCE_DIR} "
                   f"{Path(__file__).resolve().parents[2]}"]
    if sysroot:
        args += ["-iex", f"set sysroot {sysroot}"]
    script = None
    if python:
        script = tempfile.NamedTemporaryFile("w", suffix=".py", delete=False)
        script.write(python)
        script.close()
        args += ["-ex", f"source {script.name}"]
    for command in commands or []:
        args += ["-ex", command]
    if not interactive:
        args.insert(1, "-batch")
    if program:
        args.append(str(program))
    args += ["-c", str(core)]
    try:
        if interactive:
            return str(subprocess.call(args))
        result = subprocess.run(args, capture_output=True, text=True)
        return result.stdout + result.stderr
    finally:
        if script:
            os.unlink(script.name)


# --- The report ------------------------------------------------------------------

def _flags(header: Path, prefix: str) -> dict:
    flags = {}
    for name, value in re.findall(rf"#define\s+({prefix}\w+)\s+(0x[0-9a-fA-F]+)",
                                  header.read_text()):
        flags[name] = int(value, 16)
    return flags


ROOT = Path(__file__).resolve().parents[2]
RTS_FLAGS = _flags(ROOT / "minix/kernel/proc.h", "RTS_")
MF_FLAGS = _flags(ROOT / "minix/kernel/proc.h", "MF_")
MAX_NR_TASKS = 1023
ENDPOINT_SLOT_TOP = (1 << 15) - MAX_NR_TASKS
SPECIAL_ENDPOINTS = {ENDPOINT_SLOT_TOP - 1: "ANY", ENDPOINT_SLOT_TOP - 2: "NONE",
                     ENDPOINT_SLOT_TOP - 3: "SELF"}


def flag_names(value: int, flags: dict, prefix: str) -> str:
    names = [n[len(prefix):] for n, bit in flags.items() if value & bit]
    return "|".join(names) or "-"


def report(cap: Capture) -> str:
    return format_report(cap.info, cap.processes())


def format_report(info: dict, procs: list[dict]) -> str:
    """Show the processes, what each one waits for, and deadlock cycles."""
    by_endpoint = {p["endpoint"]: p for p in procs}

    def who(endpoint: int) -> str:
        if endpoint in SPECIAL_ENDPOINTS:
            return SPECIAL_ENDPOINTS[endpoint]
        p = by_endpoint.get(endpoint)
        return f"{p['name']}({endpoint})" if p else f"?({endpoint})"

    sending, receiving = RTS_FLAGS["RTS_SENDING"], RTS_FLAGS["RTS_RECEIVING"]
    lines = [f"capture {info['name']}: node {info['node']}, build {info['build']}",
             f"reason: {info['reason']}", "",
             f"{'ENDPOINT':>9} {'NAME':<14} {'PC':>10}  STATE"]
    waits = {}
    for p in procs:
        state = []
        if p["rts"] & sending:
            state.append(f"send to {who(p['sendto'])}")
            waits[p["endpoint"]] = p["sendto"]
        if p["rts"] & receiving:
            state.append(f"receive from {who(p['getfrom'])}")
            if p["getfrom"] not in SPECIAL_ENDPOINTS:
                waits.setdefault(p["endpoint"], p["getfrom"])
        other = p["rts"] & ~(sending | receiving)
        if other:
            state.append(flag_names(other, RTS_FLAGS, "RTS_"))
        if not p["rts"]:
            state.append("runnable")
        misc = p["misc"] & (MF_FLAGS.get("MF_REPLY_PEND", 0) | MF_FLAGS.get("MF_DELIVERMSG", 0)
                            | MF_FLAGS.get("MF_KCALL_RESUME", 0))
        if misc:
            state.append(f"[{flag_names(misc, MF_FLAGS, 'MF_')}]")
        lines.append(f"{p['endpoint']:>9} {p['name']:<14} {p['regs'].get('pc', 0):#10x}  "
                     + ", ".join(state))

    cycles = []
    for start in waits:
        path, node = [], start
        while node in waits and node not in path:
            path.append(node)
            node = waits[node]
        if node == start and min(path) == start:
            cycles.append(path)
    lines.append("")
    if cycles:
        for cycle in cycles:
            lines.append("deadlock: " + " -> ".join(who(e) for e in cycle + [cycle[0]]))
    else:
        lines.append("no cycle of processes that wait for each other")
    return "\n".join(lines)
