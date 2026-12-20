"""Test the reader of MINIX core files and the conversion for GDB (core.py)."""

import struct
import tempfile
import unittest
from pathlib import Path

from mxh import core, inspect
from mxh.config import HarnessError

STACK = 0x7EFFFFFF0000
TEXT = 0x400000


def note(kind: int, desc: bytes, name: bytes = b"MINIX-CORE") -> bytes:
    name += b"\0"
    pad = lambda b: b + b"\0" * (-len(b) % 4)
    return struct.pack("<III", len(name), len(desc), kind) + pad(name) + pad(desc)


def info_desc(signal: int, pid: int, command: bytes) -> bytes:
    return (struct.pack("<IIIi", 1, 56, signal, pid) + command.ljust(16, b"\0")
            + b"\0" * 24)


def write_minix_core64(path: Path, regs: dict, segments: list[tuple[int, bytes]]) -> None:
    """Write an ELF64 core file as VFS of MINIX does."""
    gregs = struct.pack("<20Q", *[regs.get(n, 0) for n in core.STACKFRAME_64])
    notes = note(1, info_desc(11, 42, b"prog")) + note(2, gregs)
    phnum = 1 + len(segments)
    offset = 64 + 56 * phnum
    headers = struct.pack("<IIQQQQQQ", inspect.PT_NOTE, 0, offset, 0, 0, len(notes), 0, 0)
    data = notes
    for vaddr, content in segments:
        headers += struct.pack("<IIQQQQQQ", inspect.PT_LOAD, 6, offset + len(data), vaddr,
                               0, len(content), len(content), 4096)
        data += content
    ident = b"\x7fELF\x02\x01\x01" + b"\0" * 9
    header = struct.pack("<16sHHIQQQIHHHHHH", ident, 4, 62, 1, 0, 64, 0, 0,
                         64, 56, phnum, 0, 0, 0)
    path.write_bytes(header + headers + data)


def write_minix_core32(path: Path, seg: list[int], regs: list[int]) -> None:
    """Write an ELF32 core file with only notes, as VFS of MINIX does on i386."""
    gregs = struct.pack("<4H", *seg) + struct.pack("<12I", *regs)
    notes = note(1, info_desc(6, 7, b"sh")) + note(2, gregs)
    headers = struct.pack("<IIIIIIII", inspect.PT_NOTE, 52 + 32, 0, 0, len(notes), 0, 0, 0)
    ident = b"\x7fELF\x01\x01\x01" + b"\0" * 9
    header = struct.pack("<16sHHIIIIIHHHHHH", ident, 4, 3, 1, 0, 52, 0, 0, 52, 32, 1, 0, 0, 0)
    path.write_bytes(header + headers + notes)


def read_gdb_core64(path: Path) -> tuple[dict, dict[int, bytes]]:
    """Read the NT_PRSTATUS registers and the PT_LOAD segments of an ELF64 core."""
    raw = path.read_bytes()
    phoff, = struct.unpack_from("<Q", raw, 0x20)
    phnum, = struct.unpack_from("<H", raw, 0x38)
    regs, segments = {}, {}
    for i in range(phnum):
        p_type, _, offset, vaddr, _, filesz, _, _ = struct.unpack_from(
            "<IIQQQQQQ", raw, phoff + 56 * i)
        if p_type == inspect.PT_LOAD:
            segments[vaddr] = raw[offset:offset + filesz]
        elif p_type == inspect.PT_NOTE:
            namesz, descsz, kind = struct.unpack_from("<III", raw, offset)
            assert kind == inspect.NT_PRSTATUS
            desc = offset + 12 + namesz + (-namesz % 4)
            values = struct.unpack_from("<27Q", raw, desc + 112)
            regs = {n: v for n, v in zip(inspect.PRSTATUS_REGS_64, values) if n}
    return regs, segments


class MinixCoreTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.path = Path(self.dir.name) / "core.42"

    def tearDown(self):
        self.dir.cleanup()

    def test_amd64_notes_and_registers(self):
        regs = {"pc": TEXT + 0x10, "sp": STACK + 0x100, "fp": STACK + 0x200, "retreg": 5,
                "r15": 15, "di": 0xD1, "cs": 0x2B, "ss": 0x23, "psw": 0x202}
        write_minix_core64(self.path, regs, [(TEXT, b"\x90" * 4096)])
        c = core.MinixCore(self.path)
        self.assertTrue(c.elf64)
        self.assertEqual((c.signal, c.pid, c.command), (11, 42, "prog"))
        self.assertEqual(c.registers["pc"], TEXT + 0x10)
        self.assertEqual(c.registers["r15"], 15)
        self.assertEqual(c.registers["di"], 0xD1)
        self.assertEqual(c.segments, [(TEXT, c.segments[0][1], 4096)])

    def test_gdb_core_has_registers_and_memory(self):
        regs = {"pc": TEXT + 0x10, "sp": STACK + 0x100, "fp": STACK + 0x200, "retreg": 5,
                "cs": 0x2B, "ss": 0x23}
        stack = bytes(range(256)) * 16
        write_minix_core64(self.path, regs, [(TEXT, b"\x90" * 4096), (STACK, stack)])
        out = self.path.with_name("core.42.gdb")
        core.MinixCore(self.path).write_gdb_core(out)
        got, segments = read_gdb_core64(out)
        self.assertEqual(got["pc"], TEXT + 0x10)
        self.assertEqual(got["sp"], STACK + 0x100)
        self.assertEqual(got["fp"], STACK + 0x200)
        self.assertEqual(got["retreg"], 5)
        self.assertEqual(segments[STACK], stack)
        self.assertEqual(segments[TEXT], b"\x90" * 4096)

    def test_ipc_stub_gives_the_caller(self):
        # The process stopped in the IPC entry routine: the saved %rbp and the
        # return address are at %rbp on the stack.
        fp = STACK + 0x80
        stack = bytearray(4096)
        struct.pack_into("<QQ", stack, 0x80, STACK + 0x400, TEXT + 0x123)
        regs = {"pc": inspect.KERNMAP_BASE_64 + 0xDF, "sp": STACK + 0x70, "fp": fp}
        write_minix_core64(self.path, regs, [(STACK, bytes(stack))])
        got = core.MinixCore(self.path).caller_registers()
        self.assertEqual(got["pc"], TEXT + 0x123)
        self.assertEqual(got["fp"], STACK + 0x400)
        self.assertEqual(got["sp"], fp + 16)

    def test_registers_outside_the_stub_stay(self):
        regs = {"pc": TEXT, "sp": STACK, "fp": STACK + 8}
        write_minix_core64(self.path, regs, [(STACK, bytes(4096))])
        self.assertEqual(core.MinixCore(self.path).caller_registers()["pc"], TEXT)

    def test_i386_registers(self):
        write_minix_core32(self.path, [1, 2, 3, 4], list(range(100, 112)))
        c = core.MinixCore(self.path)
        self.assertFalse(c.elf64)
        self.assertEqual((c.signal, c.pid, c.command), (6, 7, "sh"))
        self.assertEqual((c.registers["gs"], c.registers["ds"]), (1, 4))
        self.assertEqual((c.registers["di"], c.registers["pc"], c.registers["ss"]),
                         (100, 107, 111))

    def test_not_a_core_file(self):
        self.path.write_bytes(b"not an ELF file")
        with self.assertRaises(HarnessError):
            core.MinixCore(self.path)
        with self.assertRaises(HarnessError):
            core.MinixCore(Path(self.dir.name))

    def test_find_program(self):
        root = Path(self.dir.name)
        (root / "usr/X11R7/bin").mkdir(parents=True)
        (root / "usr/X11R7/bin/Xorg").write_bytes(b"")
        self.assertEqual(core.find_program(root, "Xorg"), root / "usr/X11R7/bin/Xorg")
        self.assertIsNone(core.find_program(root, "missing"))


if __name__ == "__main__":
    unittest.main()
