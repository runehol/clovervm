"""Compare MachineSSA scanner exports with Lean and require complete allocation."""

import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

import compare


TEST_CLOVERVM = Path(os.environ.get(
    "TEST_CLOVERVM", compare.ROOT / "build-debug/tests/test_clovervm"))


class ScannerTests(unittest.TestCase):
    def test_scanned_problems(self):
        with tempfile.TemporaryDirectory() as directory:
            report = Path(directory) / "scanner.json"
            subprocess.run(
                [TEST_CLOVERVM, "--gtest_filter=JitAllocationScanner.*",
                 f"--gtest_output=json:{report}", "--gtest_brief=1"],
                cwd=compare.ROOT, check=True, timeout=60)
            suite, = json.loads(report.read_text())["testsuites"]
            self.assertEqual(suite["name"], "JitAllocationScanner")
            self.assertTrue(suite["testsuite"])

            path = Path(directory) / "problem.json"
            for case in suite["testsuite"]:
                with self.subTest(scanner=case["name"]):
                    self.assertIn("allocation_problem", case)
                    text = case["allocation_problem"]
                    problem = json.loads(text, object_pairs_hook=compare.unique_object)
                    self.assertEqual(compare.compare(problem), "feasible")

                    # A blocked reference allocation also exits successfully.
                    path.write_text(text)
                    proc = subprocess.run(
                        [compare.LEAN, "--reference", path],
                        check=True, stdout=subprocess.PIPE, text=True, timeout=15)
                    result = json.loads(proc.stdout, object_pairs_hook=compare.unique_object)
                    self.assertIs(result["feasible"], True)
                    self.assertEqual(result["outcome"], "complete", result.get("blocked"))

                    # Compare the mechanisms under the same choices. Both
                    # runners rejecting a reference step would still agree.
                    trace = result["trace"]
                    replay = dict(problem, actions=trace)
                    status, accepted = compare.compare_actions(replay)
                    self.assertEqual(status, "feasible")
                    self.assertEqual(accepted, [True] * len(trace))
