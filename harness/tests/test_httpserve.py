"""Test that httpserve.py runs as a program.

hwloop.sh starts harness/mxh/httpserve.py as a program. Python then puts
harness/mxh first on the module path, and harness/mxh/inspect.py hides the
module inspect of Python, which argparse uses.
"""

import subprocess
import sys
import unittest
from pathlib import Path

HTTPSERVE = Path(__file__).resolve().parent.parent / "mxh" / "httpserve.py"


class HttpserveProgramTest(unittest.TestCase):
    def test_help(self):
        result = subprocess.run([sys.executable, str(HTTPSERVE), "--help"],
                                capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("usage", result.stdout)


if __name__ == "__main__":
    unittest.main()
