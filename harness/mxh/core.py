"""Core files of MINIX processes, for GDB on the host.

VFS writes a core file as an ELF core with a "MINIX-CORE" note: the signal,
the process ID and the command (NT_MINIX_ELFCORE_INFO), and the registers
as struct stackframe_s (NT_MINIX_ELFCORE_GREGS). GDB does not know these
notes. This module writes a core file with the same memory segments and a
standard NT_PRSTATUS note, which GDB reads.
"""

import struct
from pathlib import Path

from . import inspect
from .config import HarnessError

NOTE_NAME = b"MINIX-CORE"
NT_MINIX_ELFCORE_INFO = 1
NT_MINIX_ELFCORE_GREGS = 2

# struct stackframe_s of amd64 (minix/include/arch/x86_64/include/stackframe.h):
# 20 registers of 8 bytes.
STACKFRAME_64 = ["r15", "r14", "r13", "r12", "r11", "r10", "r9", "r8", "di", "si",
                 "fp", "bx", "dx", "cx", "retreg", "pc", "cs", "psw", "sp", "ss"]

# struct stackframe_s of i386 (minix/include/arch/i386/include/stackframe.h):
# 4 segment registers of 2 bytes, then 12 registers of 4 bytes.
STACKFRAME_32_SEG = ["gs", "fs", "es", "ds"]
STACKFRAME_32 = ["di", "si", "fp", "bx", "dx", "cx", "retreg", "pc", "cs", "psw", "sp", "ss"]


class FileMemory:
    """The memory segments of a core file, in the interface of
    inspect.PhysicalMemory. An "address" is an offset in the file."""

    def __init__(self, data: bytes):
        self.data = data

    def read(self, offset: int, size: int) -> bytes:
        return self.data[offset:offset + size]

    def clip(self, vaddr: int, offset: int, size: int):
        yield vaddr, offset, size


class MinixCore:
    """A core file that VFS of MINIX wrote."""

    def __init__(self, path: Path):
        self.path = path
        if not path.is_file():
            raise HarnessError(f"{path} is not a file")
        self.data = path.read_bytes()
        ident = self.data[:16]
        if ident[:4] != b"\x7fELF" or ident[4] not in (1, 2):
            raise HarnessError(f"{path} is not an ELF file")
        self.elf64 = ident[4] == 2
        e_type, = struct.unpack_from("<H", self.data, 16)
        if e_type != 4:
            raise HarnessError(f"{path} is not a core file")
        self.segments = []  # (virtual address, file offset, size)
        self.registers = None
        self.signal = self.pid = 0
        self.command = ""
        for p_type, offset, vaddr, filesz in self._program_headers():
            if p_type == inspect.PT_LOAD and filesz > 0:
                self.segments.append((vaddr, offset, filesz))
            elif p_type == inspect.PT_NOTE:
                self._read_notes(offset, filesz)
        if self.registers is None:
            raise HarnessError(f"{path} has no MINIX-CORE register note")

    def _program_headers(self):
        if self.elf64:
            phoff, = struct.unpack_from("<Q", self.data, 0x20)
            phentsize, phnum = struct.unpack_from("<HH", self.data, 0x36)
            for i in range(phnum):
                p_type, _, offset, vaddr, _, filesz, _, _ = struct.unpack_from(
                    "<IIQQQQQQ", self.data, phoff + i * phentsize)
                yield p_type, offset, vaddr, filesz
        else:
            phoff, = struct.unpack_from("<I", self.data, 0x1c)
            phentsize, phnum = struct.unpack_from("<HH", self.data, 0x2a)
            for i in range(phnum):
                p_type, offset, vaddr, _, filesz, _, _, _ = struct.unpack_from(
                    "<IIIIIIII", self.data, phoff + i * phentsize)
                yield p_type, offset, vaddr, filesz

    def _read_notes(self, offset: int, size: int) -> None:
        end = offset + size
        while offset + 12 <= end:
            namesz, descsz, kind = struct.unpack_from("<III", self.data, offset)
            offset += 12
            name = self.data[offset:offset + namesz].rstrip(b"\0")
            offset += namesz + (-namesz % 4)
            desc = self.data[offset:offset + descsz]
            offset += descsz + (-descsz % 4)
            if name != NOTE_NAME:
                continue
            if kind == NT_MINIX_ELFCORE_INFO and len(desc) >= 16:
                _, _, self.signal, self.pid = struct.unpack_from("<IIIi", desc)
                self.command = desc[16:32].split(b"\0")[0].decode(errors="replace")
            elif kind == NT_MINIX_ELFCORE_GREGS:
                self.registers = self._parse_registers(desc)

    def _parse_registers(self, desc: bytes) -> dict:
        if self.elf64:
            return dict(zip(STACKFRAME_64, struct.unpack_from("<20Q", desc)))
        regs = dict(zip(STACKFRAME_32_SEG, struct.unpack_from("<4H", desc)))
        regs.update(zip(STACKFRAME_32, struct.unpack_from("<12I", desc, 8)))
        return regs

    def read(self, vaddr: int, size: int) -> bytes | None:
        """Read process memory from the segments. None if it is not there."""
        for base, offset, length in self.segments:
            if base <= vaddr and vaddr + size <= base + length:
                start = offset + vaddr - base
                return self.data[start:start + size]
        return None

    def caller_registers(self) -> dict:
        """Give the registers for GDB (amd64): if the process stopped in an IPC
        entry routine of the kernel, the registers of its caller.

        The kernel maps the routines (usermapped_glo_ipc.S) into each
        process, but a core file does not have them, and they have no unwind
        information. Each routine makes a frame with %rbp: the saved %rbp is
        at %rbp and the return address at %rbp + 8.
        """
        regs = self.registers
        base = inspect.KERNMAP_BASE_64
        if not self.elf64 or not base <= regs["pc"] < base + inspect.KERNMAP_SIZE_64:
            return regs
        frame = self.read(regs["fp"], 16)
        if frame is None:
            return regs
        saved_fp, ret = struct.unpack("<QQ", frame)
        return dict(regs, fp=saved_fp, pc=ret, sp=regs["fp"] + 16)

    def write_gdb_core(self, out: Path) -> None:
        """Write a core file that GDB reads."""
        inspect.write_core(FileMemory(self.data), self.segments, out,
                           registers=self.caller_registers(), pid=max(self.pid, 1),
                           elf64=self.elf64)

    def summary(self) -> str:
        return (f"{self.path.name}: command {self.command or '?'}, pid {self.pid}, "
                f"signal {self.signal}, {len(self.segments)} memory segments, "
                f"pc {self.registers['pc']:#x}")


def find_program(destdir: Path, command: str) -> Path | None:
    """Return the program file of a command name in the installed tree."""
    for directory in inspect.PROGRAM_DIRS + ["usr/X11R7/bin"]:
        path = destdir / directory / command
        if path.is_file():
            return path
    return None
