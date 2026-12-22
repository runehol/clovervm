"""Campaign tests for the isolated host Python environment."""

import contextlib
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

try:
    from hypothesis import given, settings
except ModuleNotFoundError as exc:
    if exc.name == "hypothesis":
        raise unittest.SkipTest("install tests/materializer_differential/requirements.txt for campaigns")
    raise

from campaign import coverage, main, run_campaign
from compare import FIXTURES
from strategies import Locations, valid_fixtures


class CampaignTests(unittest.TestCase):
    def check_sequence(self, fixture, *parts):
        classes = {}
        for phases in parts:
            self.assertLessEqual(len(phases), 3)
            for phase in phases:
                self.assertLessEqual(len(phase), 6)
                self.assertEqual(len(phase), len({dst for dst, _ in phase}))
                for dst, src in phase:
                    self.assertEqual(dst[0], src[0])
                    for location in (dst, src):
                        cls = location[0]
                        self.assertIn(cls, ("x", "d"))
                        if location[1:].startswith("stack"):
                            slot = int(location[6:])
                            self.assertIn(slot, range(len(fixture["stack_slots"])))
                            self.assertEqual(classes.setdefault(slot, cls), cls)
                        else:
                            pair = fixture["scratch"]["gpr" if cls == "x" else "simd"]
                            index = int(location[1:])
                            self.assertIn(index, range(64))
                            self.assertNotIn(index, pair.values())

    @settings(max_examples=100, deadline=None)
    @given(fixture=valid_fixtures())
    def test_generation_invariants(self, fixture):
        for pair in fixture["scratch"].values():
            self.assertEqual(len(set(pair.values())), 2)
            for register in pair.values():
                self.assertIn(register, range(64))
        slots = fixture["stack_slots"]
        self.assertLessEqual(len(slots), 6)
        self.assertEqual(len(slots), len({slot["offset"] for slot in slots}))
        blocks = fixture["blocks"]
        ids = {block["id"] for block in blocks}
        self.assertEqual(len(ids), len(blocks))
        self.assertIn(len(blocks), range(1, 6))
        instructions = []
        for block in blocks:
            self.assertLessEqual(len(block["body"]), 4)
            term = block["terminator"]
            entry = block["entry"]
            for instruction in [*block["body"], term]:
                instructions.append(instruction["id"])
                self.check_sequence(fixture, entry, instruction["before"])
                entry = []
            if term["kind"] == "terminal":
                continue
            arms = [term] if term["kind"] == "unconditional_branch" else [term["true"], term["false"]]
            for edge in arms:
                self.assertIn(edge["target"], ids)
                self.check_sequence(fixture, term["exit"], edge["transfers"])
        self.assertEqual(len(instructions), len(set(instructions)))

    def test_arm_classes_fork_after_exit(self):
        common = Locations({"x": [], "d": []}, 2)
        common.bind(0, "x")
        taken, other = common.fork(), common.fork()
        self.assertEqual(taken.available("d"), [1])
        taken.bind(1, "x")
        self.assertEqual(other.available("d"), [1])
        other.bind(1, "d")
        self.assertEqual(taken.available("d"), [])
        self.assertEqual(other.available("x"), [0])
        self.assertEqual(common.available("d"), [1])

    def test_seed_replay_and_empty_bounds(self):
        def collect():
            inputs = []

            def compare(fixture, **kwargs):
                inputs.append(fixture)
                for block in fixture["blocks"]:
                    self.assertEqual(block["body"], [])
                    self.assertEqual(block["entry"], [])
                    term = block["terminator"]
                    self.assertEqual(term["before"], [])
                    self.assertEqual(term.get("exit", []), [])
                    for edge in (term, term.get("true", {}), term.get("false", {})):
                        self.assertEqual(edge.get("transfers", []), [])
                return {"blocks": []}

            with patch("campaign.assert_equivalent", side_effect=compare):
                report = run_campaign(seed=42, examples=12, max_blocks=1, max_body=0,
                                      max_phases=0, max_assignments=0)
            self.assertEqual(len(inputs), 12)
            self.assertEqual(report["comparisons"], len(inputs))
            self.assertFalse(any(report["coverage"].values()))
            return inputs

        self.assertEqual(collect(), collect())

    def test_observed_coverage(self):
        def flags(name):
            fixture = json.loads((FIXTURES / f"{name}.json").read_bytes())
            graph = json.loads((FIXTURES / f"{name}.expected.json").read_bytes())
            return {key for key, value in coverage(fixture, graph).items() if value}

        self.assertEqual(flags("arm_cancellation"), {"helper", "cycle_save", "cancelled_swap"})
        self.assertEqual(flags("example"), {"helper", "cycle_save", "stack_copy", "both_classes"})
        self.assertEqual(flags("mixed_classes"), {"helper", "stack_copy", "both_classes"})
        self.assertEqual(flags("stack_swap"), {"cycle_save", "stack_copy"})
        self.assertEqual(flags("first_appearance"), set())

    def test_campaign_failure_metadata(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            with contextlib.redirect_stderr(io.StringIO()):
                code = main(["--cpp", str(root / "missing"), "--seed", "34", "--examples", "1",
                             "--failure-dir", directory])
            self.assertEqual(code, 2)
            reports = list(root.glob("failure-*/run.json"))
            self.assertTrue(reports)
            for path in reports:
                report = json.loads(path.read_bytes())
                self.assertEqual(report["outcome"], "runner_failure")
                self.assertEqual(report["runners"]["cpp"]["status"], "launch_error")
                self.assertEqual(report["runners"]["lean"]["status"], "success")
                self.assertEqual(report["campaign"]["seed"], 34)
                self.assertEqual(report["campaign"]["examples"], 1)
                self.assertEqual(report["campaign"]["phases"], ["reuse", "generate"])
                self.assertGreater(report["campaign"]["comparisons"], 0)
                self.assertTrue((path.parent / "input.json").is_file())

    def test_invalid_options(self):
        for option in ("--max-blocks", "--max-body", "--max-phases", "--max-assignments",
                       "--examples", "--timeout"):
            with self.subTest(option=option), contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(main([option, "-1"]), 2)


if __name__ == "__main__":
    unittest.main()
