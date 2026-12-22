#!/usr/bin/env python3
"""Run the regression programs and vfsbench on a real computer over SSH.

Usage: hwtest.py HOST KEY

HOST runs a network boot with the overlay of hwkit.sh (the programs in
/root/kit, and the public half of KEY in /root/.ssh/authorized_keys).
The script runs each check of REGRESS_CHECKS whose program is one C file
in the kit, with a time limit of 120 s, and writes a line for each
failure. Then it writes the time of getpid, lseek and fstat (vfsbench)
for 1, 4 and 8 processes. The checks that need a disk, the C compiler or
a shell script of the harness are not run.
"""
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
from mxh.suites import REGRESS_CHECKS  # noqa: E402

TIME_LIMIT = 120
SINGLE_FILE = re.compile(r"cc (?:-\S+ )*-o (\S+) \1\.c(?: -l\S+)*")


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__.strip().splitlines()[2], file=sys.stderr)
        return 2
    host, key = sys.argv[1:]
    ssh = ["ssh", "-i", key, "-o", "StrictHostKeyChecking=no",
           "-o", "UserKnownHostsFile=/dev/null", "-o", "LogLevel=ERROR",
           "-o", "BatchMode=yes", f"root@{host}"]
    kit = subprocess.run(ssh + ["ls /root/kit"], capture_output=True, text=True,
                         check=True).stdout.split()
    passed = failed = not_run = 0
    for title, compile_cmd, run_cmd in REGRESS_CHECKS:
        m = SINGLE_FILE.fullmatch(compile_cmd)
        if not m or m.group(1) not in kit or not run_cmd.startswith("./"):
            not_run += 1
            continue
        try:
            r = subprocess.run(ssh + [f"cd /root/kit && {run_cmd}"], capture_output=True,
                               text=True, timeout=TIME_LIMIT)
            ok = r.returncode == 0 and "FAIL" not in r.stdout
            out = (r.stdout + r.stderr)[-400:]
        except subprocess.TimeoutExpired:
            ok, out = False, f"no end in {TIME_LIMIT} s"
        if ok:
            passed += 1
        else:
            failed += 1
            print(f"FAIL  {m.group(1)}: {title}")
            print("      " + out.strip().replace("\n", "\n      "))
    print(f"regress: {passed} passed, {failed} failed, {not_run} not run")
    for op in ("getpid", "lseek", "fstat"):
        for nproc in (1, 4, 8):
            r = subprocess.run(ssh + [f"/root/kit/vfsbench {op} {nproc} 200000"],
                               capture_output=True, text=True, timeout=TIME_LIMIT)
            print("vfsbench:", r.stdout.strip().splitlines()[-1] if r.stdout.strip() else r.stderr)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
