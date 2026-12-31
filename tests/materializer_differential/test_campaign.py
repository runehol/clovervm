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

from campaign import _input_features, _mixed_scratch, coverage, main, run_campaign
from compare import FIXTURES
from strategies import Locations, valid_fixtures


class CampaignTests(unittest.TestCase):
    def check_sequence(self, fixture, *parts):
        def cell(location):
            cls = location[0]
            self.assertIn(cls, ("x", "d"))
            if location[1:].startswith("stack"):
                slot = int(location[6:])
                self.assertIn(slot, range(len(fixture["stack_slots"])))
                return slot
            pair = fixture["scratch"]["gpr" if cls == "x" else "simd"]
            index = int(location[1:])
            self.assertIn(index, range(64))
            self.assertNotIn(index, pair.values())
            return location

        types = {}
        for phases in parts:
            self.assertLessEqual(len(phases), 3)
            for phase in phases:
                self.assertLessEqual(len(phase), 6)
                writes = {}
                for dst, src in phase:
                    self.assertEqual(dst[0], src[0])
                    self.assertEqual(types.setdefault(cell(src), src[0]), src[0])
                    key = cell(dst)
                    if isinstance(key, int):
                        self.assertNotEqual(fixture["stack_slots"][key]["kind"], "frame_header")
                    self.assertNotIn(key, writes)
                    writes[key] = dst[0]
                types.update(writes)

    def check_frame(self, slots):
        self.assertEqual(len(slots), len({(slot["kind"], slot["byte_offset"]) for slot in slots}))
        spills = outgoing = 0
        for slot in slots:
            self.assertEqual(slot["byte_offset"] % 8, 0)
            index = slot["byte_offset"] // 8
            if slot["kind"] == "frame_header":
                self.assertIn(index, range(2))
            elif slot["kind"] == "incoming_parameter":
                self.assertIn(index, range(2, 2**28))
            elif slot["kind"] == "spill_slot":
                self.assertLess(index, 0)
                spills = max(spills, -index)
            else:
                self.assertEqual(slot["kind"], "outgoing_call_argument")
                self.assertGreaterEqual(index, 0)
                outgoing = max(outgoing, index + 1)
        # Both reservations round up independently to 16 bytes.
        self.assertLessEqual((spills + 1) // 2 + (outgoing + 1) // 2, 2**27)

    def test_directed_fixture_frames(self):
        for path in FIXTURES.glob("*.json"):
            if not path.name.endswith(".expected.json"):
                with self.subTest(path=path.name):
                    self.check_frame(json.loads(path.read_bytes())["stack_slots"])

    @settings(max_examples=100, deadline=None)
    @given(fixture=valid_fixtures())
    def test_generation_invariants(self, fixture):
        self.assertEqual(fixture["version"], 3)
        for pair in fixture["scratch"].values():
            self.assertEqual(len(set(pair.values())), 2)
            for register in pair.values():
                self.assertIn(register, range(64))
        self.assertLessEqual(len(fixture["stack_slots"]), 6)
        self.check_frame(fixture["stack_slots"])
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
        common = Locations({"x": [], "d": []}, range(2), [0, 1])
        common.types[0] = "x"
        taken, other = common.fork(), common.fork()
        self.assertEqual(taken.available("d"), [1])
        taken.types[1] = "x"
        self.assertEqual(other.available("d"), [1])
        other.types[1] = "d"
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

        self.assertEqual(flags("alias_reuse"), {"same_offset_distinct_areas", "slot_retyped", "stack_copy", "both_classes"})
        self.assertEqual(flags("opposing_dependencies"), {
            "stack_copy", "both_classes", "slot_retyped", "opposing_dependencies",
        })
        self.assertEqual(flags("mixed_cycle"), {
            "helper", "stack_copy", "cycle_save", "both_classes", "slot_retyped",
            "same_offset_distinct_areas", "mixed_cycle", "mixed_scratch", "opposing_dependencies",
        })
        self.assertNotIn("slot_retyped", flags("slot_reuse"))

    def test_dependencies_require_opposite_directions_in_one_phase(self):
        slots = [{"byte_offset": -8}, {"byte_offset": -16}]
        left = [["x0", "xstack0"], ["dstack0", "d1"]]
        right = [["d0", "dstack1"], ["xstack1", "x1"]]
        self.assertEqual(_input_features(slots, [left, right]), {"slot_retyped"})
        self.assertEqual(_input_features(slots, [left + right]),
                         {"slot_retyped", "opposing_dependencies"})

    def test_cycle_excludes_incoming_path_and_includes_registers(self):
        slots = [{"byte_offset": -8}, {"byte_offset": -16}]
        tail = [["x0", "xstack0"]]
        cycle = [["dstack0", "d1"], ["d1", "dstack1"], ["xstack1", "xstack0"]]
        self.assertIn("mixed_cycle", _input_features(slots, [tail + cycle]))
        separate = [["x0", "xstack0"], ["xstack0", "x0"],
                    ["d0", "dstack1"], ["dstack1", "d0"]]
        self.assertNotIn("mixed_cycle", _input_features(slots, [separate]))

    def test_mixed_scratch_requires_a_live_save(self):
        save = ["load", "dsaved", "dstack0"]
        temp = ["load", "xtemporary", "xstack1"]
        use = ["store", "dstack1", "dsaved"]
        self.assertTrue(_mixed_scratch([save, temp, use]))
        self.assertFalse(_mixed_scratch([save, use, temp]))
        self.assertFalse(_mixed_scratch([save, ["original", 1], temp, use]))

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
