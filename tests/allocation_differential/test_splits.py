"""Run the same split and placement requests through Lean and the C++ allocator."""

from copy import deepcopy
from itertools import product
import json
import subprocess
import unittest
from unittest.mock import patch

import compare


def fixture(name):
    return json.loads((compare.FIXTURES / (name + ".json")).read_text())


def cut(bundle, slot, index, transfer):
    return {"split": {"bundle": ["result", bundle], "slice": slot,
                      "index": index, "transfer": transfer}}


class SplitTests(unittest.TestCase):
    def test_all_cuts_in_one_batch(self):
        # Each candidate sees its own untouched copy of the same four occurrences.
        # Reverse bundle order so action resolution cannot depend on packing order.
        data = fixture("allocation-fanout")
        template = data["live_ranges"][0]
        template["occurrences"].append({
            "position": 9, "kind": "use", "anchor": ["operand", 2, 0],
            "requirement": "any_register", "benefits_from_register": True})
        ranges, actions = [], []
        candidates = product(range(6), [None, *range(13)])
        for i, (index, transfer) in enumerate(candidates):
            live = deepcopy(template)
            # Separate the copies in time so each has the same register capacity.
            for occurrence in live["occurrences"]:
                occurrence["anchor"][1] += 3 * i
                occurrence["position"] += 12 * i
            point = None if transfer is None else transfer + 12 * i
            ranges.append(live)
            actions.append(cut(3 * i, 0, index, point))
        data.update(live_ranges=ranges[::-1], actions=actions)
        status, bits = compare.compare_actions(data)
        self.assertEqual(status, "feasible")
        self.assertIn(True, bits)
        self.assertIn(False, bits)

    def test_repeated_receivers(self):
        data = fixture("allocation-fanout")
        data["actions"] = data["actions"][:3]
        self.assertEqual(compare.compare_actions(data), ("feasible", [False, True, True]))

    def test_empty_slices_and_shifting_indices(self):
        data = fixture("allocation-reload")
        data["live_ranges"][0]["occurrences"][1]["position"] = 10
        data["actions"] = [
            cut(0, 0, 1, 2), cut(0, 1, 1, 10),  # Isolate [2, 10).
            cut(0, 1, 1, 6), cut(0, 1, 1, 4),   # Shift [6, 10) to index 3.
            cut(0, 2, 1, 8), cut(0, 3, 1, 8)]
        self.assertEqual(compare.compare_actions(data),
                         ("feasible", [True, True, True, True, False, True]))

    def test_independent_definition_and_index_bounds(self):
        data = fixture("allocation")
        data["actions"] = [
            cut(10, 0, 2**32 + 2, None), cut(10, 2**64 - 1, 2, None),
            cut(10, 0, 2, None), cut(11, 0, 1, 4), cut(10, 0, 1, 2)]
        self.assertEqual(compare.compare_actions(data),
                         ("feasible", [False, False, True, True, True]))

    def test_bad_fixture_after_valid_split(self):
        data = fixture("allocation")
        for bad in (cut(12, 0, 1, 8), cut(10, 0, 1, -1)):
            with self.subTest(bad=bad):
                data["actions"] = [cut(10, 0, 2, None), bad]
                self.assertEqual(compare.compare(data), "rejected")


def place(bundle, location, slot=0):
    return {"place": {"bundle": ["result", bundle], "slice": slot, "location": location}}


class PlacementTests(unittest.TestCase):
    def test_shared_histories(self):
        for name, bits in (
                # The full-instruction temporary evicts both half-instruction
                # occupants. One retry is blocked and both succeed on x1.
                ("allocation-actions", [True, True, True, True, True, False, True, True]),
                ("allocation-fanout", [False, True, True, False, True, True, True]),
                ("allocation-spill-reuse", [True, True, True])):
            with self.subTest(name=name):
                self.assertEqual(compare.compare_actions(fixture(name)), ("feasible", bits))

    def test_equal_priority_and_assigned_split(self):
        data = fixture("allocation-actions")
        # Two identical, splittable ranges have equal eviction weight.
        other = deepcopy(data["live_ranges"][0])
        for o in other["occurrences"]:
            o["anchor"][1] += 2
        data["live_ranges"] = [data["live_ranges"][0], other]
        data["actions"] = [place(0, "x0"), place(2, "x0"), cut(0, 0, 1, 2),
                           cut(2, 0, 1, 2), place(2, "x1", 1)]
        self.assertEqual(compare.compare_actions(data),
                         ("feasible", [True, False, False, True, True]))

    def test_frame_space_for_actions(self):
        data = fixture("allocation-spill-reuse")
        cell = data["target"]["fixed_cells"][0]
        minimum = -(2**31)
        cell["byte_offset"] = minimum
        self.assertEqual(compare.compare_actions(data), ("rejected", []))
        cell["byte_offset"] += 32 * len(data["actions"])
        self.assertEqual(compare.compare_actions(data), ("feasible", [True, True, True]))
        cell["byte_offset"] -= 1
        self.assertEqual(compare.compare_actions(data), ("rejected", []))
        data["actions"] = []
        cell["byte_offset"] = minimum
        self.assertEqual(compare.compare_actions(data), ("feasible", []))

    def test_spill_width_freshness_and_interference(self):
        data = fixture("allocation-spill-reuse")
        # The SIMD definition now overlaps the first GPR definition.
        data["live_ranges"][1]["occurrences"][0]["position"] = 1
        slot = {"spill": 0, "size": 8}
        next_slot = {"spill": 1, "size": 8}
        data["actions"] = [place(1, next_slot), place(1, {"spill": 0, "size": 4}),
                           place(1, slot), place(2, slot), place(2, next_slot),
                           place(4, slot)]
        self.assertEqual(compare.compare_actions(data),
                         ("feasible", [False, False, True, False, True, True]))

    def test_hotter_spill_evicts_across_classes_and_preserves_slot_index(self):
        data = fixture("allocation-spill-reuse")
        hotter = data["live_ranges"][1]["occurrences"][0]
        hotter["position"] = 1
        hotter["benefits_from_register"] = True
        slot = {"spill": 0, "size": 8}
        data["actions"] = [place(1, slot), place(2, slot), place(1, slot),
                           place(1, {"spill": 1, "size": 8}), place(4, slot)]
        self.assertEqual(compare.compare_actions(data),
                         ("feasible", [True, True, False, True, True]))

    def test_fixed_cell_alias_and_retry(self):
        data = fixture("allocation-reload")
        data["target"]["fixed_cells"] *= 2
        # Lean retains index 1, C++ serializes the first matching offset.
        data["live_ranges"][0]["occurrences"][0]["requirement"] = "xstack1"
        data["actions"] = [cut(0, 0, 1, 2), place(0, "xstack1"),
                           place(0, "x1", 1), place(0, "x0", 1)]
        self.assertEqual(compare.compare_actions(data),
                         ("feasible", [True, True, False, True]))

    def test_fixed_cell_width_checked_before_placement(self):
        data = fixture("allocation-spill-reuse")
        data["target"]["fixed_cells"].append({"byte_offset": -8, "size": 4})
        data["live_ranges"] = data["live_ranges"][:1]
        data["live_ranges"][0]["occurrences"][0]["requirement"] = "xstack0"
        data["actions"] = [place(1, "xstack1"), place(1, "xstack0")]
        self.assertEqual(compare.compare_actions(data), ("feasible", [False, True]))

    def test_invalid_placement_format(self):
        data = fixture("allocation-reload")
        for bad in ("d0", "t0", "xstack1", {"spill": -1, "size": 8}):
            with self.subTest(location=bad):
                data["actions"] = [cut(0, 0, 1, 2), place(0, bad)]
                self.assertEqual(compare.compare_actions(data), ("rejected", []))


class SplitComparisonTests(unittest.TestCase):
    def setUp(self):
        data = fixture("allocation-fanout")
        data["actions"] = data["actions"][:3]
        self.problem = data
        report = fixture("allocation-fanout.expected")
        steps = report["steps"][:3]
        self.report = dict(feasible=report["feasible"], bundles=report["bundles"],
                           accepted=[step["accepted"] for step in steps],
                           assignment=steps[-1]["assignment"])

    def compare_report(self, modified):
        results = [subprocess.CompletedProcess([], 0, json.dumps(r), "")
                   for r in (self.report, modified)]
        with patch("compare.subprocess.run", side_effect=results):
            compare.compare(self.problem)

    def test_acceptance(self):
        self.compare_report(self.report)
        for bits, error in (([True, True, True], AssertionError), ([False], ValueError),
                            ([0, True, True], ValueError)):
            with self.subTest(bits=bits), self.assertRaises(error):
                self.compare_report(dict(self.report, accepted=bits))

    def test_detects_changed_and_malformed_locations(self):
        self.problem = fixture("allocation-fanout")
        steps = fixture("allocation-fanout.expected")["steps"]
        self.report.update(accepted=[s["accepted"] for s in steps],
                           assignment=steps[-1]["assignment"])
        self.compare_report(self.report)
        for location, error in (({"spill": 1, "size": 8}, AssertionError),
                                ("x0", AssertionError), (None, AssertionError),
                                ("d0", ValueError), ("any_register", ValueError),
                                ({"spill": False, "size": 8}, ValueError),
                                ({"spill": 0, "size": 4}, ValueError),
                                ({"spill": 0, "size": 8.0}, ValueError)):
            with self.subTest(location=location), self.assertRaises(error):
                modified = deepcopy(self.report)
                modified["assignment"][0][0]["location"] = location
                self.compare_report(modified)

    def test_partition_order_and_child_fields(self):
        for change in ("missing", "extra", "order", "incoming", "outgoing", "weight"):
            with self.subTest(change=change):
                modified = deepcopy(self.report)
                slices = modified["assignment"][0]
                if change == "missing":
                    slices.pop()
                elif change == "extra":
                    slices.append(slices[-1])
                elif change == "order":
                    slices.reverse()
                elif change == "incoming":
                    slices[1]["incoming"] = 2
                elif change == "outgoing":
                    slices[0]["outgoing"] = 2
                else:
                    slices[-1]["weight"] += 1
                with self.assertRaises(AssertionError):
                    self.compare_report(modified)
