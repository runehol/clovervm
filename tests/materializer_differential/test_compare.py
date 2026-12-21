"""Run with host CPython: python3 -m unittest discover -s tests/materializer_differential."""

import contextlib
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from compare import (CPP, FIXTURES, LEAN, GraphMismatch, RunnerFailure, assert_equivalent,
                     canonical, main, run_runner)


class DirectedTests(unittest.TestCase):
    def test_real_runners(self):
        inputs = {path for path in FIXTURES.glob("*.json") if not path.name.endswith(".expected.json")}
        self.assertTrue(inputs)
        self.assertEqual({path.with_suffix(".expected.json") for path in inputs},
                         set(FIXTURES.glob("*.expected.json")))
        for path in sorted(inputs):
            with self.subTest(fixture=path.stem):
                expected = json.loads(path.with_suffix(".expected.json").read_bytes())
                assert_equivalent(path.read_bytes(), expected=expected)

    @staticmethod
    def loop_fixture(value):
        fixture = json.loads((FIXTURES / "example.json").read_bytes())
        fixture["blocks"] = [{
            "id": value, "entry": [], "body": [{"id": value, "before": []}],
            "terminator": {"kind": "unconditional_branch", "id": (1 << 64) - 1 - value,
                           "before": [], "exit": [], "target": value, "transfers": [[["x0", "x1"]]]},
        }]
        return fixture

    def test_id_bounds(self):
        for value in (0, (1 << 64) - 1):
            fixture = self.loop_fixture(value)
            term = fixture["blocks"][0]["terminator"]
            helper = [value, "unconditional"]
            assert_equivalent(fixture, expected={"blocks": [
                {"id": value, "body": [["original", value]],
                 "terminator": {"kind": term["kind"], "id": term["id"], "target": helper}},
                {"id": helper, "body": [["mov", "x0", "x1"]],
                 "terminator": {"kind": term["kind"], "target": value}},
            ]})

    def test_reject_out_of_range_ids(self):
        fixture = self.loop_fixture(0)
        block = fixture["blocks"][0]
        body, term = block["body"][0], block["terminator"]
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "input.json"
            for name, obj, key in [("block", block, "id"), ("body", body, "id"),
                                   ("terminator", term, "id"), ("target", term, "target")]:
                original = obj[key]
                for invalid in (-1, 1 << 64):
                    obj[key] = invalid
                    path.write_text(json.dumps(fixture), encoding="utf-8")
                    for runner in (CPP, LEAN):
                        with self.subTest(field=name, value=invalid, runner=runner.name):
                            result = run_runner(runner, path, 15)
                            self.assertEqual(result.status, "rejected", result.stderr)
                            diagnostic = b"expected nonnegative integer" if runner == CPP else key.encode() + b":"
                            self.assertIn(diagnostic, result.stderr)
                obj[key] = original


def graph(body):
    return {"blocks": [{"id": 0, "body": body, "terminator": {"kind": "terminal", "id": 1}}]}


class CompareTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="materializer-tests-")
        self.addCleanup(temp.cleanup)
        self.directory = Path(temp.name)
        self.failures = self.directory / "failures"
        self.input = FIXTURES / "example.json"
        self.data = self.input.read_bytes()
        self.good = self.runner("good", f"print({json.dumps(graph([]))!r})")

    def runner(self, name, program):
        path = self.directory / name
        path.write_text(f"#!{sys.executable}\nimport sys\n{program}\n", encoding="utf-8")
        path.chmod(0o700)
        return path

    def compare(self, cpp, **kwargs):
        assert_equivalent(self.data, cpp=cpp, lean=self.good, failure_dir=self.failures, **kwargs)

    def test_object_order_is_irrelevant(self):
        other = self.runner("other", """print('{"blocks":[{"terminator":{"id":1,"kind":"terminal"},"body":[],"id":0}]}')""")
        self.compare(other, expected=graph([]))
        self.assertFalse(self.failures.exists())

    def test_graph_schema(self):
        for item in [["mov", "x0", "v1"], ["load", "x1", "x0"], ["store", "x1", "xstack0"],
                     ["mov", "x64", "x3"], ["load", "xsaved", "xstack00"], ["original", True],
                     ["original", 1.0], ["original", 1 << 64], ["unknown"], [], None]:
            with self.subTest(item=item), self.assertRaises(ValueError):
                canonical(graph([item]))
        for result in [{}, {"blocks": []}, {"blocks": [None]}, dict(graph([]), extra=1)]:
            with self.subTest(result=result), self.assertRaises(ValueError):
                canonical(result)
        bad = graph([])
        bad["blocks"][0]["terminator"] = {"kind": "unconditional_branch", "id": 1, "target": 5}
        with self.assertRaisesRegex(ValueError, "unresolved"):
            canonical(bad)

    def test_agreement_cannot_override_expected(self):
        expected = graph([["mov", "x0", "x1"]])
        with self.assertRaises(GraphMismatch) as caught:
            self.compare(self.good, expected=expected)
        artifact = caught.exception.artifact_dir
        self.assertEqual(expected, json.loads((artifact / "expected.json").read_bytes()))
        diff = (artifact / "difference.diff").read_text()
        self.assertIn("+++ cpp", diff)
        self.assertIn("+++ lean", diff)
        self.assertIn("--- expected", diff)

    def test_mismatch_retains_replayable_commands(self):
        other = self.runner("other", "from pathlib import Path\n"
                            f"assert Path(sys.argv[1]).read_bytes() == {self.data!r}\n"
                            f"print({json.dumps(graph([['original', 2]]))!r})")
        with self.assertRaises(GraphMismatch) as caught:
            self.compare(other)
        artifact = caught.exception.artifact_dir
        self.assertEqual((artifact / "input.json").read_bytes(), self.data)
        report = json.loads((artifact / "run.json").read_bytes())
        self.assertEqual("mismatch", report["outcome"])
        for name in ("cpp", "lean"):
            run = report["runners"][name]
            self.assertEqual("success", run["status"])
            self.assertEqual(subprocess.check_output(run["command"]), (artifact / f"{name}.stdout").read_bytes())
        self.assertIn("original", (artifact / "difference.diff").read_text())

    def test_runner_failures_do_not_look_like_mismatches(self):
        cases = {
            "rejected": 'print("bad fixture", file=sys.stderr)\nsys.exit(1)',
            "crashed": 'import signal\nsignal.raise_signal(signal.SIGTERM)',
            "timeout": 'import time\ntime.sleep(10)',
            "unexpected_stderr": 'print("warning", file=sys.stderr)',
            "invalid_output": 'print("not JSON")',
            "launch_error": None,
        }
        artifacts = set()
        for status, program in cases.items():
            with self.subTest(status=status):
                exe = self.runner(status, program) if program else self.directory / "missing"
                with self.assertRaises(RunnerFailure) as caught:
                    self.compare(exe, timeout=0.5 if status == "timeout" else 15)
                artifact = caught.exception.artifact_dir
                artifacts.add(artifact)
                report = json.loads((artifact / "run.json").read_bytes())
                self.assertEqual("runner_failure", report["outcome"])
                self.assertEqual(status, report["runners"]["cpp"]["status"])
                self.assertEqual("success", report["runners"]["lean"]["status"])
                self.assertTrue((artifact / "lean.stdout").read_bytes())
                self.assertFalse((artifact / "difference.diff").exists())
                if status == "rejected":
                    self.assertIn(b"bad fixture", (artifact / "cpp.stderr").read_bytes())
        self.assertEqual(len(cases), len(artifacts))

    def test_identically_malformed_results_fail(self):
        for text in ['{}', '{"blocks":[],"blocks":[]}', '{"blocks":[{"id":0}]}', 'null']:
            with self.subTest(text=text):
                invalid = self.runner("invalid", f"print({text!r})")
                with self.assertRaises(RunnerFailure):
                    assert_equivalent({}, cpp=invalid, lean=invalid, failure_dir=self.failures)

    def test_cli_exit_codes(self):
        def invoke(cpp, *args):
            with contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()):
                return main(["--cpp", str(cpp), "--lean", str(self.good), "--failure-dir", str(self.failures),
                             *args, str(self.input)])
        self.assertEqual(0, invoke(self.good))
        self.assertEqual(1, invoke(self.good, "--expected", str(self.input.with_suffix(".expected.json"))))
        self.assertEqual(2, invoke(self.directory / "missing"))
        self.assertEqual(2, invoke(self.good, "--timeout", "nan"))


if __name__ == "__main__":
    unittest.main()
