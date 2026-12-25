"""Compare final bundle membership and occurrence order against Lean."""

from copy import deepcopy
import json
import subprocess
import unittest
from unittest.mock import patch

import compare


def occurrence(position, kind, anchor, requirement="any_location"):
    return {"position": position, "kind": kind, "anchor": anchor,
            "requirement": requirement, "benefits_from_register": False}


def problem(ranges, edges):
    data = json.loads((compare.FIXTURES / "allocation.json").read_text())
    data["live_ranges"] = [
        {"type": "gpr64", "occurrences": [
            occurrence(start, "def", ["result", i]),
            occurrence(exit_position, "use", ["edge_argument", i, 0])]}
        for i, (start, exit_position) in enumerate(ranges)
    ]
    data["connections"] = [
        ["block_edge", ["edge_argument", src, 0], ["result", dst]]
        for src, dst in edges
    ]
    return data


class PackingTests(unittest.TestCase):
    def test_empty_and_singletons(self):
        data = problem([], [])
        self.assertEqual(compare.compare(data), "feasible")
        for i, ty in enumerate(("simd128", "gpr32", "tagged_gpr64", "simd64", "gpr64")):
            data["live_ranges"].append({
                "type": ty, "occurrences": [occurrence(1, "def", ["result", 10 - i])]})
        data["live_ranges"].append({
            "type": "gpr64", "occurrences": [occurrence(3, "def", ["clobber", 0, 0], "x0")]})
        self.assertEqual(compare.compare(data), "feasible")

    def test_merge_through_retired_slots_and_backedge(self):
        data = problem([(1, 2), (5, 6), (9, 10), (13, 14)],
                       [(1, 2), (0, 1), (2, 3), (3, 0)])
        self.assertEqual(compare.compare(data), "feasible")

    def test_interleaved_merges_and_late_conflict(self):
        # Merge [A, B] with [C, D] in physical order A, C, B, D.
        # Starting D earlier makes it overlap B only at the final comparison.
        for start in (13, 9):
            with self.subTest(start=start):
                data = problem([(1, 2), (9, 10), (5, 6), (start, 14)],
                               [(0, 1), (2, 3), (1, 3)])
                self.assertEqual(compare.compare(data), "feasible")

    def test_touching_and_live_through_reused_operand(self):
        data = problem([(1, 2)], [])
        uses = data["live_ranges"][0]["occurrences"]
        uses[1:] = [occurrence(4, "use", ["operand", 1, i]) for i in (1, 0)]
        data["live_ranges"].append({
            "type": "gpr64", "occurrences": [occurrence(5, "def", ["result", 1])]})
        data["connections"] = [["same_as_input", ["operand", 1, 1], ["result", 1]]]
        self.assertEqual(compare.compare(data), "feasible")
        # A later use prevents coalescing. Keep the operand order unchanged.
        uses.append(occurrence(6, "use", ["operand", 2, 0]))
        self.assertEqual(compare.compare(data), "feasible")


class ComparisonTests(unittest.TestCase):
    def setUp(self):
        self.report = json.loads((compare.FIXTURES / "allocation.expected.json").read_text())

    def compare_report(self, modified):
        def success(report):
            return subprocess.CompletedProcess([], 0, json.dumps(report), "")

        with patch("compare.subprocess.run", side_effect=[success(self.report), success(modified)]):
            return compare.compare({})

    def test_outer_order_is_irrelevant(self):
        modified = deepcopy(self.report)
        modified["bundles"].reverse()
        modified["assignment"].reverse()
        self.assertEqual(self.compare_report(modified), "feasible")

    def test_coverage_stays_with_its_bundle_and_preserves_touching_intervals(self):
        modified = deepcopy(self.report)
        modified["assignment"].reverse()
        with self.assertRaises(AssertionError):
            self.compare_report(modified)
        modified = deepcopy(self.report)
        modified["assignment"][0][0]["coverage"] = [[1, 5], [7, 10]]
        with self.assertRaises(AssertionError):
            self.compare_report(modified)

    def test_detects_incorrect_packing_even_when_infeasible(self):
        self.report["feasible"] = False
        for change in ("type", "order", "missing", "membership", "count"):
            with self.subTest(change=change):
                modified = deepcopy(self.report)
                bundles = modified["bundles"]
                first, second = bundles
                if change == "type":
                    first["type"] = "tagged_gpr64"
                elif change == "order":
                    first["anchors"][1:3] = first["anchors"][1:3][::-1]
                elif change == "missing":
                    first["anchors"].pop()
                elif change == "membership":
                    second["anchors"].append(first["anchors"].pop())
                else:
                    first["anchors"].extend(bundles.pop()["anchors"])
                    modified["assignment"].pop()
                with self.assertRaises(AssertionError):
                    self.compare_report(modified)

    def test_malformed_bundle_output(self):
        for bundles in (None, [{}], [{"type": "gpr64", "anchors": []}],
                        self.report["bundles"] * 2,
                        [{"type": "gpr64", "anchors": [["result", True]]}]):
            with self.subTest(bundles=bundles), self.assertRaises(ValueError):
                self.compare_report(dict(self.report, bundles=bundles))
