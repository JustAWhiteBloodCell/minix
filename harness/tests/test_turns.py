"""Tests of the turns of builds (mxh/turns.py)."""

import contextlib
import io
import os
import signal
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

from mxh import config, turns


class TurnsTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.cfg = config.Config(Path("/repo"), Path(tmp.name), 1, 1024, "x",
                                 Path(tmp.name) / "cache")
        self.out = io.StringIO()

    def test_one_build_at_a_time_in_order(self):
        events = []

        def build(number):
            with turns.build_turn(self.cfg, f"build {number}"):
                events.append(("start", number))
                time.sleep(0.05)
                events.append(("end", number))

        threads = [threading.Thread(target=build, args=(i,)) for i in range(4)]
        with contextlib.redirect_stdout(self.out):
            for t in threads:
                t.start()
                time.sleep(0.01)
            for t in threads:
                t.join()
        self.assertEqual(events, [(e, i) for i in range(4) for e in ("start", "end")])
        self.assertIn("build 0 in /repo", self.out.getvalue())
        self.assertEqual(list((self.cfg.cache / "turns").iterdir()), [])

    def test_a_build_that_was_killed_does_not_stop_the_others(self):
        code = ("import sys, time; from pathlib import Path; from mxh import config, turns\n"
                f"cfg = config.Config(Path('/repo'), Path('/'), 1, 1, 'x', Path({str(self.cfg.cache)!r}))\n"
                "with turns.build_turn(cfg, 'killed'):\n"
                "    print('ready', flush=True); time.sleep(60)")
        proc = subprocess.Popen([sys.executable, "-c", code], stdout=subprocess.PIPE,
                                cwd=Path(__file__).resolve().parent.parent)
        self.assertEqual(proc.stdout.readline(), b"ready\n")
        os.kill(proc.pid, signal.SIGKILL)
        proc.wait()
        proc.stdout.close()
        self.assertEqual(len(list((self.cfg.cache / "turns").iterdir())), 1)
        signal.alarm(10)
        with contextlib.redirect_stdout(self.out), turns.build_turn(self.cfg, "next"):
            pass
        signal.alarm(0)
        self.assertEqual(list((self.cfg.cache / "turns").iterdir()), [])


if __name__ == "__main__":
    unittest.main()
