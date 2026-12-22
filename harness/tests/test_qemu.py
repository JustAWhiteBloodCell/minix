"""Tests of the start of QEMU (mxh/qemu.py)."""

import subprocess
import sys
import unittest

from mxh import qemu

SETUP = f"""
import ctypes, os
libc = ctypes.CDLL(None, use_errno=True)
libc.syscall({qemu.SYS_IO_URING_SETUP}, 0, None)
print(ctypes.get_errno(), os.getpid())
"""


class QemuTest(unittest.TestCase):
    def test_no_io_uring(self):
        with subprocess.Popen(qemu.command([sys.executable, "-c", SETUP]),
                              stdout=subprocess.PIPE, text=True) as proc:
            error, pid = map(int, proc.stdout.read().split())
        self.assertEqual(error, 1)  # EPERM; without the filter EINVAL
        self.assertEqual(pid, proc.pid)


if __name__ == "__main__":
    unittest.main()
