"""Run the same split requests through Lean and the C++ allocator."""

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
