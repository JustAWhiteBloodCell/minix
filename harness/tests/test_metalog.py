"""Tests of the METALOG of an update build (distrib/sets/Makefile).

An update build appends an entry to METALOG for each file that it installs
again. METALOG_REMOVE_DUPLICATES keeps the last entry of each path, and
makefs uses the size of the entry. install(1) writes the path as it gets
the target directory: "./usr/etc//rc" for a target that ends with "/". The
filter used the path as it is the key, so the old entry "./usr/etc/rc" and
the new entry "./usr/etc//rc" both stayed, and mtree kept the old one. The
image then had the new file cut to the old size (/usr/etc/rc ended in the
middle of a line, and rc stopped with a syntax error).
"""

import re
import subprocess
import unittest
from pathlib import Path

MAKEFILE = Path(__file__).resolve().parents[2] / "distrib" / "sets" / "Makefile"


def remove_duplicates_program() -> str:
    """The awk program of METALOG_REMOVE_DUPLICATES, with make's "$$" as
    "$"."""
    text = MAKEFILE.read_text()
    match = re.search(r"^METALOG_REMOVE_DUPLICATES=\s*\\\n\s*\$\{TOOL_AWK\} '(.*)'$",
                      text, re.M)
    if match is None:
        raise AssertionError("METALOG_REMOVE_DUPLICATES not found")
    return match.group(1).replace("$$", "$")


class RemoveDuplicatesTest(unittest.TestCase):

    def run_filter(self, lines: list[str]) -> list[str]:
        result = subprocess.run(["awk", remove_duplicates_program()],
                                input="\n".join(lines) + "\n", text=True,
                                capture_output=True, check=True)
        return sorted(result.stdout.splitlines())

    def test_keeps_the_last_entry_of_a_path(self):
        out = self.run_filter(["./bin/sh type=file size=1",
                               "./bin/sh type=file size=2"])
        self.assertEqual(out, ["./bin/sh type=file size=2"])

    def test_a_double_slash_is_the_same_path(self):
        out = self.run_filter(["./usr/etc/rc type=file size=13095",
                               "./usr/etc//rc type=file size=13203"])
        self.assertEqual(out, ["./usr/etc/rc type=file size=13203"])


if __name__ == "__main__":
    unittest.main()
