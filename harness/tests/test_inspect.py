"""Test the memory dump reader, the page walk and the core file writer of inspect.py."""

import struct
import tempfile
import unittest
from pathlib import Path

from mxh import inspect

PAGE = inspect.PAGE


def write_dump(path: Path, segments: list[tuple[int, bytes]]) -> None:
    """Write an ELF64 file with PT_LOAD segments at physical addresses, as QEMU does."""
    phoff = 64
    offset = phoff + 56 * len(segments)
    headers, data = b"", b""
    for paddr, content in segments:
        headers += struct.pack("<IIQQQQQQ", inspect.PT_LOAD, 0, offset + len(data), 0,
                               paddr, len(content), len(content), 0)
        data += content
    ident = b"\x7fELF\x02\x01\x01" + b"\0" * 9
    header = struct.pack("<16sHHIQQQIHHHHHH", ident, 4, 62, 1, 0, phoff, 0, 0,
                         64, 56, len(segments), 0, 0, 0)
    path.write_bytes(header + headers + data)


def read_core_segments(path: Path) -> dict[int, bytes]:
    """Read the PT_LOAD segments of an ELF32 core file: virtual address -> data."""
    raw = path.read_bytes()
    phoff, = struct.unpack_from("<I", raw, 0x1c)
    phnum, = struct.unpack_from("<H", raw, 0x2c)
    out = {}
    for i in range(phnum):
        p_type, offset, vaddr, _, filesz, _, _, _ = struct.unpack_from(
            "<IIIIIIII", raw, phoff + 32 * i)
        if p_type == inspect.PT_LOAD:
            out[vaddr] = raw[offset:offset + filesz]
    return out


class PagingTest(unittest.TestCase):
    """A page directory at 0x1000 maps:

    * virtual 0x08048000 -> physical 0x3000 (4 KiB user page, table at 0x2000)
    * virtual 0x08049000 -> physical 0x4000 (user page, contiguous with the
      page above)
    * virtual 0xF0400000 -> physical 0x400000 (4 MiB kernel page)
    """

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        directory = [0] * 1024
        user = inspect.PTE_PRESENT | inspect.PTE_USER
        directory[0x08048000 >> 22] = 0x2000 | user
        directory[0xF0400000 >> 22] = 0x400000 | 0x80 | inspect.PTE_PRESENT
        table = [0] * 1024
        table[(0x08048000 >> 12) & 0x3FF] = 0x3000 | user
        table[(0x08049000 >> 12) & 0x3FF] = 0x4000 | user
        low = (b"\0" * PAGE + struct.pack("<1024I", *directory)
               + struct.pack("<1024I", *table) + b"A" * PAGE + b"B" * PAGE)
        self.dump = Path(self.tmp.name) / "memory.elf"
        write_dump(self.dump, [(0, low), (0x400000, b"K" * inspect.BIG_PAGE)])
        self.mem = inspect.PhysicalMemory(self.dump)
        self.cr3 = 0x1000
        self.cr4 = inspect.CR4_PSE

    def tearDown(self):
        self.mem.map.close()
        self.mem.file.close()
        self.tmp.cleanup()

    def test_read_across_segments_and_holes(self):
        self.assertEqual(self.mem.read(0x3000, 2), b"AA")
        self.assertEqual(self.mem.read(0x400000, 1), b"K")
        self.assertIsNone(self.mem.read(0x300000, 1))

    def test_mappings_join_contiguous_pages(self):
        found = inspect.runs(inspect.mappings(self.mem, self.cr3, self.cr4))
        self.assertEqual(found, [(0x08048000, 0x3000, 2 * PAGE),
                                 (0xF0400000, 0x400000, inspect.BIG_PAGE)])

    def test_user_mappings_leave_out_kernel_pages(self):
        found = inspect.runs(inspect.mappings(self.mem, self.cr3, self.cr4, user=True))
        self.assertEqual(found, [(0x08048000, 0x3000, 2 * PAGE)])

    def test_translate(self):
        self.assertEqual(inspect.translate(self.mem, self.cr3, self.cr4, 0x08049010), 0x4010)
        self.assertEqual(inspect.translate(self.mem, self.cr3, self.cr4, 0xF0400123), 0x400123)
        self.assertIsNone(inspect.translate(self.mem, self.cr3, self.cr4, 0x10000000))

    def test_pae_without_long_mode_is_refused(self):
        with self.assertRaises(inspect.HarnessError):
            list(inspect.mappings(self.mem, self.cr3, inspect.CR4_PAE))

    def test_core_file_has_virtual_segments_and_registers(self):
        core = Path(self.tmp.name) / "proc.core"
        maps = inspect.runs(inspect.mappings(self.mem, self.cr3, self.cr4))
        inspect.write_core(self.mem, maps, core, registers={"pc": 0x08048010, "sp": 0x0804a000})
        segments = read_core_segments(core)
        self.assertEqual(segments[0x08048000], b"A" * PAGE + b"B" * PAGE)
        self.assertEqual(segments[0xF0400000][:1], b"K")
        raw = core.read_bytes()
        # pr_reg starts 72 bytes into the NT_PRSTATUS descriptor; eip is
        # register 12 and esp is register 15.
        desc = raw.index(b"CORE\0") + 8
        regs = struct.unpack_from("<17I", raw, desc + 72)
        self.assertEqual(regs[12], 0x08048010)
        self.assertEqual(regs[15], 0x0804a000)


class LongModePagingTest(unittest.TestCase):
    """A 4-level page table at 0x1000 maps:

    * virtual 0x400000 -> physical 0x6000 (4 KiB user page; tables at
      0x2000, 0x3000 and 0x4000)
    * virtual 0x7F4000000000 -> physical 0x7000 (4 KiB user page: the IPC
      entry code, tables at 0x8000, 0x9000 and 0xA000)
    * virtual 0xFFFFFFFF80000000 -> physical 0x200000 (2 MiB kernel page,
      tables at 0xB000 and 0xC000)
    """

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        user = inspect.PTE_PRESENT | inspect.PTE_USER | 2
        kernel = inspect.PTE_PRESENT | 2
        tables = {a: [0] * 512 for a in (0x1000, 0x2000, 0x3000, 0x4000, 0x8000,
                                         0x9000, 0xA000, 0xB000, 0xC000)}

        def index(vaddr, shift):
            return (vaddr >> shift) & 0x1FF

        def chain(vaddr, addrs, leaf, flags):
            for (table, shift), nxt in zip(zip(addrs, (39, 30, 21, 12)), addrs[1:] + [leaf]):
                tables[table][index(vaddr, shift)] = nxt | flags

        chain(0x400000, [0x1000, 0x2000, 0x3000, 0x4000], 0x6000, user)
        chain(0x7F4000000000, [0x1000, 0x8000, 0x9000, 0xA000], 0x7000, user)
        kva = 0xFFFFFFFF80000000
        tables[0x1000][index(kva, 39)] = 0xB000 | kernel
        tables[0xB000][index(kva, 30)] = 0xC000 | kernel
        tables[0xC000][index(kva, 21)] = 0x200000 | inspect.PTE_LARGE | kernel
        low = bytearray(0xD000)
        for addr, entries in tables.items():
            low[addr:addr + PAGE] = struct.pack("<512Q", *entries)
        # A frame of an IPC routine in the page at 0x6000 (virtual 0x400000):
        # the saved %rbp and the return address.
        low[0x6100:0x6110] = struct.pack("<QQ", 0x400200, 0x401234)
        low[0x7000:0x7004] = b"IPC!"
        self.dump = Path(self.tmp.name) / "memory.elf"
        write_dump(self.dump, [(0, bytes(low)), (0x200000, b"K" * (2 * 2**20))])
        self.mem = inspect.PhysicalMemory(self.dump)
        self.cr3 = 0x1000

    def tearDown(self):
        self.mem.map.close()
        self.mem.file.close()
        self.tmp.cleanup()

    def test_mappings_with_large_pages_and_upper_half(self):
        found = inspect.runs(inspect.mappings(self.mem, self.cr3, 0, long_mode=True))
        self.assertEqual(found, [(0x400000, 0x6000, PAGE),
                                 (0x7F4000000000, 0x7000, PAGE),
                                 (0xFFFFFFFF80000000, 0x200000, 2 * 2**20)])

    def test_user_mappings_leave_out_kernel_pages(self):
        found = inspect.runs(inspect.mappings(self.mem, self.cr3, 0, user=True,
                                              long_mode=True))
        self.assertEqual([m[0] for m in found], [0x400000, 0x7F4000000000])

    def test_translate(self):
        self.assertEqual(inspect.translate_64(self.mem, self.cr3, 0x400123), 0x6123)
        self.assertEqual(inspect.translate_64(self.mem, self.cr3, 0xFFFFFFFF80123456),
                         0x323456)
        self.assertIsNone(inspect.translate_64(self.mem, self.cr3, 0x500000))

    def test_unwind_of_an_ipc_routine(self):
        regs = {"pc": 0x7F400000008F, "fp": 0x400100, "sp": 0x4000F0}
        caller = inspect.unwind_ipc_stub(self.mem, self.cr3, regs)
        self.assertEqual((caller["pc"], caller["sp"], caller["fp"]),
                         (0x401234, 0x400110, 0x400200))
        other = {"pc": 0x401000, "fp": 0x400100, "sp": 0x4000F0}
        self.assertEqual(inspect.unwind_ipc_stub(self.mem, self.cr3, other), other)

    def test_core_file_is_elf64_with_x86_64_registers(self):
        core = Path(self.tmp.name) / "proc.core"
        maps = inspect.runs(inspect.mappings(self.mem, self.cr3, 0, user=True,
                                             long_mode=True))
        inspect.write_core(self.mem, maps, core, elf64=True,
                           registers={"pc": 0x401000, "sp": 0x7EFFFFFFF000, "r15": 15})
        raw = core.read_bytes()
        self.assertEqual(raw[4], 2)  # ELFCLASS64
        self.assertEqual(struct.unpack_from("<H", raw, 18)[0], 62)  # EM_X86_64
        phoff, = struct.unpack_from("<Q", raw, 0x20)
        phnum, = struct.unpack_from("<H", raw, 0x38)
        loads = {}
        for i in range(phnum):
            p_type, _, offset, vaddr, _, filesz, _, _ = struct.unpack_from(
                "<IIQQQQQQ", raw, phoff + 56 * i)
            if p_type == inspect.PT_LOAD:
                loads[vaddr] = raw[offset:offset + filesz]
        self.assertEqual(loads[0x7F4000000000][:4], b"IPC!")
        # pr_reg starts 112 bytes into the NT_PRSTATUS descriptor: r15 is
        # register 0, rip register 16 and rsp register 19.
        desc = raw.index(b"CORE\0") + 8
        regs = struct.unpack_from("<27Q", raw, desc + 112)
        self.assertEqual((regs[0], regs[16], regs[19]), (15, 0x401000, 0x7EFFFFFFF000))

    def test_registers_of_long_mode(self):
        text = ("CPU#0\nRAX=0000000000000001 RBX=0000000000000002\n"
                "R8 =0000000000000008 R15=000000000000000f\n"
                "RIP=ffffffff80408af2 RFL=00000282\n"
                "CR0=8001003b CR2=0 CR3=0000000002d30000 CR4=00000620\n"
                "EFER=0000000000000501\n")
        cpu, = inspect.parse_registers(text)
        self.assertEqual((cpu["rip"], cpu["r8"], cpu["cr3"]),
                         (0xFFFFFFFF80408AF2, 8, 0x2D30000))
        self.assertTrue(cpu["efer"] & inspect.EFER_LMA)


class ReportTest(unittest.TestCase):
    INFO = {"name": "c", "node": "node1", "build": "b", "reason": "test"}

    @staticmethod
    def proc(endpoint, name, rts=0, sendto=0, getfrom=0):
        return {"endpoint": endpoint, "name": name, "rts": rts, "misc": 0,
                "sendto": sendto, "getfrom": getfrom, "regs": {"pc": 0}}

    def test_registers_of_all_cpus(self):
        text = ("CPU#0\nEAX=00000001 EBX=00000002\nEIP=f041b602 EFL=00000206\n"
                "CR0=8001003b CR2=0 CR3=0053f000 CR4=00000690\n"
                "CPU#1\nEIP=00001000\nCR0=0 CR2=0 CR3=00001000 CR4=00000010\n")
        cpus = inspect.parse_registers(text)
        self.assertEqual([c["cr3"] for c in cpus], [0x53F000, 0x1000])
        self.assertEqual(cpus[0]["eip"], 0xF041B602)

    def test_deadlock_cycle(self):
        send = inspect.RTS_FLAGS["RTS_SENDING"]
        receive = inspect.RTS_FLAGS["RTS_RECEIVING"]
        procs = [self.proc(0, "pm", rts=send, sendto=1),
                 self.proc(1, "vfs", rts=send, sendto=0),
                 self.proc(2, "sh", rts=receive, getfrom=0)]
        text = inspect.format_report(self.INFO, procs)
        self.assertIn("deadlock: pm(0) -> vfs(1) -> pm(0)", text)
        self.assertIn("receive from pm(0)", text)

    def test_no_deadlock(self):
        receive = inspect.RTS_FLAGS["RTS_RECEIVING"]
        any_endpoint = inspect.ENDPOINT_SLOT_TOP - 1
        procs = [self.proc(0, "pm", rts=receive, getfrom=any_endpoint),
                 self.proc(1, "sh")]
        text = inspect.format_report(self.INFO, procs)
        self.assertIn("receive from ANY", text)
        self.assertIn("runnable", text)
        self.assertIn("no cycle", text)


if __name__ == "__main__":
    unittest.main()
