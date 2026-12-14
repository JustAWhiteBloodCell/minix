"""Examine the memory of a capture (see capture.py) with the symbols of its build.

The guest memory dump holds physical memory. Each MINIX process has its own
page table, so this module walks the page table of a process (i386, without
PAE) and writes an ELF core file of its virtual address space. GDB reads the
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

from . import build
from . import capture as capture_mod
from .config import Config, HarnessError

PT_LOAD = 1
PT_NOTE = 4
NT_PRSTATUS = 1
PAGE = 4096
BIG_PAGE = 4 * 2**20
USER_TOP = 0xF0000000  # MINIX i386 user space ends below the kernel
PTE_PRESENT = 1 << 0
PTE_USER = 1 << 2
CR4_PSE = 1 << 4
CR4_PAE = 1 << 5

# i386 core file register order (user_regs_struct), with the names of the
# fields of the MINIX struct stackframe_s.
PRSTATUS_REGS = ["bx", "cx", "dx", "si", "di", "fp", "retreg", "ds", "es", "fs", "gs",
                 None, "pc", "cs", "psw", "sp", "ss"]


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

    def u32(self, paddr: int) -> int | None:
        data = self.read(paddr, 4)
        return None if data is None else struct.unpack("<I", data)[0]


def mappings(mem: PhysicalMemory, cr3: int, cr4: int, user: bool = False):
    """Yield (virtual, physical, size) for each present page.

    With user, yield only the pages that user mode can access: the memory
    of the process, and the kernel pages that the kernel maps for all
    processes (for example the IPC entry code).
    """
    if cr4 & CR4_PAE:
        raise HarnessError("the guest uses PAE paging; only 32-bit paging is supported")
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


def runs(maps) -> list[tuple[int, int, int]]:
    """Join pages that are contiguous in virtual and physical memory."""
    out = []
    for vaddr, paddr, size in maps:
        if out and out[-1][0] + out[-1][2] == vaddr and out[-1][1] + out[-1][2] == paddr:
            out[-1] = (out[-1][0], out[-1][1], out[-1][2] + size)
        else:
            out.append((vaddr, paddr, size))
    return out


def translate(mem: PhysicalMemory, cr3: int, cr4: int, vaddr: int) -> int | None:
    pde = mem.u32((cr3 & ~0xFFF) + 4 * (vaddr >> 22))
    if pde is None or not pde & 1:
        return None
    if (cr4 & CR4_PSE) and (pde & 0x80):
        return (pde & 0xFFC00000) | (vaddr & 0x3FFFFF)
    pte = mem.u32((pde & ~0xFFF) + 4 * ((vaddr >> 12) & 0x3FF))
    if pte is None or not pte & 1:
        return None
    return (pte & ~0xFFF) | (vaddr & 0xFFF)


# --- Core files for GDB ---------------------------------------------------------

def _prstatus(registers: dict | None, pid: int) -> bytes:
    regs = [registers.get(name, 0) if (registers and name) else 0 for name in PRSTATUS_REGS]
    # struct elf_prstatus of i386: signal info, pid fields and times (72
    # bytes), the registers, and pr_fpvalid.
    head = struct.pack("<iiihhII4I", 0, 0, 0, 0, 0, 0, 0, pid, 0, 0, 0) + b"\0" * 32
    return head + struct.pack("<17I", *[r & 0xFFFFFFFF for r in regs]) + struct.pack("<I", 0)


def _note(name: bytes, kind: int, desc: bytes) -> bytes:
    name += b"\0"
    pad = lambda b: b + b"\0" * (-len(b) % 4)
    return struct.pack("<III", len(name), len(desc), kind) + pad(name) + pad(desc)


def write_core(mem: PhysicalMemory, segments: list[tuple[int, int, int]], path: Path,
               registers: dict | None = None, pid: int = 1) -> None:
    """Write an i386 ELF core file with the virtual memory segments (vaddr, paddr, size)."""
    segments = [s for s in segments if mem.read(s[1], 1) is not None]
    note = _note(b"CORE", NT_PRSTATUS, _prstatus(registers, pid))
    phnum = 1 + len(segments)
    offset = 52 + 32 * phnum
    note_offset = offset
    offset += len(note)
    offset += -offset % PAGE
    with open(path, "wb") as out:
        ident = b"\x7fELF\x01\x01\x01" + b"\0" * 9
        out.write(struct.pack("<16sHHIIIIIHHHHHH", ident, 4, 3, 1, 0, 52, 0, 0,
                              52, 32, phnum, 0, 0, 0))
        out.write(struct.pack("<IIIIIIII", PT_NOTE, note_offset, 0, 0, len(note), 0, 0, 0))
        data_offset = offset
        for vaddr, _, size in segments:
            out.write(struct.pack("<IIIIIIII", PT_LOAD, data_offset, vaddr, 0,
                                  size, size, 7, PAGE))
            data_offset += size
        out.write(note)
        out.seek(offset)
        for _, paddr, size in segments:
            out.write(mem.read(paddr, size))


# --- The capture ------------------------------------------------------------------

def parse_registers(text: str) -> list[dict]:
    """Parse 'info registers -a' into one dict for each CPU."""
    cpus = []
    for block in re.split(r"\nCPU#\d+\n|^CPU#\d+\n", text):
        values = dict((k.lower(), int(v, 16)) for k, v in
                      re.findall(r"\b(E[A-Z]{2}|CR[0-4])=([0-9a-fA-F]+)", block))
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
        self.work = path / "inspect"
        self.work.mkdir(exist_ok=True)
        self._procs = None

    # Program files with symbols.

    def kernel_file(self) -> Path:
        return self.snapshot / "kernel"

    def program_file(self, name: str) -> Path | None:
        """Return the program file of a process name, from the build snapshot."""
        if name == "kernel":
            return self.kernel_file()
        for module in self.snapshot.glob("mod*_*"):
            if module.name.split("_", 1)[1] == name:
                return module
        service = self.snapshot / "service" / name
        return service if service.is_file() else None

    # Address spaces.

    def kernel_core(self) -> Path:
        """Write a core file of the kernel address space (once)."""
        core = self.work / "kernel.core"
        if not core.is_file():
            maps = runs(m for m in mappings(self.mem, self.cr3, self.cr4) if m[0] >= USER_TOP)
            write_core(self.mem, maps, core, registers=None, pid=1)
        return core

    def process_core(self, proc: dict) -> Path:
        """Write a core file of the user address space of a process."""
        core = self.work / f"{proc['name']}.{proc['endpoint']}.core"
        if not core.is_file():
            maps = runs(mappings(self.mem, proc["cr3"], self.cr4, user=True))
            # GDB needs a positive process ID; endpoints can be 0 or negative.
            write_core(self.mem, maps, core, registers=proc["regs"],
                       pid=abs(proc["endpoint"]) + 1)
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

    def find(self, name: str) -> dict:
        matches = [p for p in self.processes()
                   if p["name"] == name or str(p["endpoint"]) == name]
        if not matches:
            raise HarnessError(f"no process '{name}' in the capture; see 'mxh inspect'")
        if len(matches) > 1:
            raise HarnessError(f"more than one process '{name}': use an endpoint: "
                               + ", ".join(str(p["endpoint"]) for p in matches))
        return matches[0]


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
    })
print("MXHJSON" + json.dumps(out))
"""


def run_gdb(program: Path | None, core: Path, commands: list[str] | None = None,
            python: str | None = None, interactive: bool = False) -> str:
    """Run GDB on a core file. Return the output, or run it on the terminal."""
    args = ["gdb", "-nx", "-q", "-ex", "set pagination off", "-ex", "set confirm off"]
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
