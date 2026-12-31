"""Compare packed bundles and their initial slices against Lean."""

from copy import deepcopy
import json
import subprocess
import unittest
from unittest.mock import patch

import compare


def occurrence(position, kind, anchor, requirement="any_location"):
    return {"position": position, "kind": kind, "anchor": anchor,
            "requirement": requirement}


def problem(ranges, edges):
    data = json.loads((compare.FIXTURES / "allocation.json").read_text())
    data["live_ranges"] = [
        {"type": "gpr64_raw", "occurrences": [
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
    def test_initial_priorities_and_fixed_cells(self):
        data = problem([], [])
        # Lean preserves index 1. C++ finds the first matching extent at 0.
        data["target"]["fixed_cells"] = [{"kind": "incoming_parameter", "size": 8, "byte_offset": -8}] * 2
        for i, (ty, pos, req) in enumerate([
                ("gpr64_raw", 1, "any_location"), ("gpr64_raw", 3, "any_register"),
                ("simd64", 4, "any_register"), ("gpr64_raw", 7, "x3"),
                ("gpr64_tagged", 9, "tstack1"), ("gpr32_raw", 11, "w0"),
                ("simd128", 13, "q0"), ("simd64", 15, "d0")]):
            definition = occurrence(pos, "def", ["result", i], req)
            data["live_ranges"].append({"type": ty, "occurrences": [definition]})
        self.assertEqual(compare.compare(data), "feasible")

    def test_incompatible_packed_slice_with_frequency_changes_and_gaps(self):
        data = problem([(1, 2), (9, 12), (19, 22)], [(0, 1), (1, 2)])
        data["frequencies"] = [[0, 1], [8, 10], [18, 1000000000]]
        for live_range in data["live_ranges"]:
            live_range["occurrences"][0]["requirement"] = "any_location_prefer_register"
        data["live_ranges"][0]["occurrences"][1]["requirement"] = "x0"
        data["live_ranges"][2]["occurrences"][0]["requirement"] = "x1"
        self.assertEqual(compare.compare(data), "feasible")

    def test_empty_and_singletons(self):
        data = problem([], [])
        self.assertEqual(compare.compare(data), "feasible")
        for i, ty in enumerate(("simd128", "gpr32_raw", "gpr64_tagged", "simd64", "gpr64_raw")):
            data["live_ranges"].append({
                "type": ty, "occurrences": [occurrence(1, "def", ["result", 10 - i])]})
        data["live_ranges"].append({
            "type": "gpr64_raw", "occurrences": [occurrence(3, "def", ["clobber", 0, 0], "x0")]})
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
            "type": "gpr64_raw", "occurrences": [occurrence(5, "def", ["result", 1])]})
        data["connections"] = [["same_as_input", ["operand", 1, 1], ["result", 1]]]
        self.assertEqual(compare.compare(data), "feasible")
        # A later use prevents coalescing. Keep the operand order unchanged.
        uses.append(occurrence(6, "use", ["operand", 2, 0]))
        self.assertEqual(compare.compare(data), "feasible")


class ComparisonTests(unittest.TestCase):
    def setUp(self):
        self.report = json.loads((compare.FIXTURES / "allocation.expected.json").read_text())
        self.report["accepted"] = []

    def compare_report(self, modified, cells=()):
        def success(report):
            return subprocess.CompletedProcess([], 0, json.dumps(report), "")

        with patch("compare.subprocess.run", side_effect=[success(self.report), success(modified)]):
            return compare.compare({"target": {"fixed_cells": cells}})

    def test_detects_each_initial_slice_field(self):
        changes = {"begin": 1, "end": 4, "incoming": 0, "outgoing": 10,
                   "coverage": [[1, 10]], "requirement": "any_location",
                   "first_incompatible": 2, "splittable": False,
                   "rank": 1, "weight": 2926, "location": "x0"}
        self.assertEqual(set(changes), compare.SLICE_FIELDS)
        for field, value in changes.items():
            with self.subTest(field=field):
                modified = deepcopy(self.report)
                # Change the compatible slice for a standalone requirement mutation.
                index = 1 if field == "requirement" else 0
                modified["assignment"][index][0][field] = value
                with self.assertRaises((AssertionError, ValueError)):
                    self.compare_report(modified)

    def test_strict_slice_field_types_and_presence(self):
        for field, value in (("begin", False), ("rank", False), ("splittable", 1),
                             ("weight", 2925.0), ("first_incompatible", 3.0)):
            with self.subTest(field=field):
                modified = deepcopy(self.report)
                modified["assignment"][0][0][field] = value
                with self.assertRaises(ValueError):
                    self.compare_report(modified)
        for field in compare.SLICE_FIELDS:
            with self.subTest(missing=field):
                modified = deepcopy(self.report)
                del modified["assignment"][0][0][field]
                with self.assertRaises(ValueError):
                    self.compare_report(modified)

    def test_stack_identity_includes_offset_and_width(self):
        self.report["assignment"][1][0]["requirement"] = "xstack0"
        modified = deepcopy(self.report)
        modified["assignment"][1][0]["requirement"] = "xstack1"
        cells = [{"kind": "incoming_parameter", "size": 8, "byte_offset": -8}, {"kind": "incoming_parameter", "size": 8, "byte_offset": -8}]
        self.assertEqual(self.compare_report(modified, cells), "feasible")
        cells[1]["byte_offset"] = -16
        with self.assertRaises(AssertionError):
            self.compare_report(modified, cells)
        cells[1] = {"kind": "incoming_parameter", "size": 4, "byte_offset": -8}
        with self.assertRaises(ValueError):
            self.compare_report(modified, cells)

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
                    first["type"] = "gpr64_tagged"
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
        for bundles in (None, [{}], [{"type": "gpr64_raw", "anchors": []}],
                        self.report["bundles"] * 2,
                        [{"type": "gpr64_raw", "anchors": [["result", True]]}]):
            with self.subTest(bundles=bundles), self.assertRaises(ValueError):
                self.compare_report(dict(self.report, bundles=bundles))
