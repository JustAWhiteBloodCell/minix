"""Tests of 'mxh check': the jobs and the results (no node starts)."""

import tempfile
import unittest
from pathlib import Path

from mxh import check, config


class JobsTest(unittest.TestCase):
    def setUp(self):
        self.cfg = config.load()

    def test_posix_list(self):
        tests = check.posix_tests(self.cfg)
        self.assertIn("79", tests)
        self.assertIn("sh1", tests)
        self.assertNotIn("\\", tests)

    def test_posix_has_one_job_for_each_test(self):
        jobs = check.make_jobs(self.cfg, ["smoke", "posix"], {})
        self.assertEqual(jobs[0].name, "smoke")
        self.assertFalse(jobs[0].shares_node)
        self.assertEqual([j.only for j in jobs[1:]], check.posix_tests(self.cfg))
        self.assertTrue(all(j.shares_node for j in jobs[1:]))

    def test_longest_jobs_first(self):
        times = {"posix 79": 400.0, "smoke": 5.0, "threads": 120.0}
        jobs = check.make_jobs(self.cfg, ["smoke", "threads", "posix"], times)
        self.assertEqual([j.name for j in jobs[:2]], ["posix 79", "threads"])
        # Jobs with no time come before the jobs that took less than UNKNOWN_TIME.
        self.assertEqual(jobs[-1].name, "smoke")

    def test_times_are_saved(self):
        with tempfile.TemporaryDirectory() as tmp:
            cfg = config.Config(self.cfg.repo, Path(tmp), 1, 1024, "x")
            ok = check.Job("smoke", status=0, seconds=4.04)
            bad = check.Job("posix", "3", status=1, seconds=9.0)
            check.save_times(cfg, [ok, bad])
            self.assertEqual(check.load_times(cfg), {"smoke": 4.0})

    def test_host_suite_is_refused(self):
        with self.assertRaises(config.HarnessError):
            check.make_jobs(self.cfg, ["amd64-boot"], 1)


class ResultsTest(unittest.TestCase):
    def test_count(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "x.log"
            log.write_text("# suite\nPASS  a\nFAIL  b\nPASS  c\nsome PASS\n")
            self.assertEqual(check.count_results(log), (2, ["FAIL  b"]))

    def test_report_lists_failures(self):
        job = check.Job("regress", node="node4", status=1, passed=3, failed=["FAIL  x"])
        text = check.report([job], 10.0)
        self.assertIn("regress: FAIL  x", text)
        self.assertIn("exit status 1; node node4", text)

    def test_report_has_one_posix_line(self):
        jobs = [check.Job("posix", "1", status=0, seconds=2.0),
                check.Job("posix", "2", status=1, seconds=3.0),
                check.Job("posix", "3")]
        text = check.report(jobs, 10.0)
        line = [l for l in text.splitlines() if l.startswith("posix ")][0]
        self.assertEqual(line.split()[:3], ["posix", "1", "2"])
        self.assertIn("not ok: 2 3", line)
        self.assertIn("posix 3: did not run", text)


if __name__ == "__main__":
    unittest.main()
