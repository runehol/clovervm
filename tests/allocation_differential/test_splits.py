"""Run the same split and placement requests through Lean and the C++ allocator."""

from copy import deepcopy
from itertools import product
import json
from pathlib import Path
import subprocess
import tempfile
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
            "requirement": "any_register"})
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

    def test_fanout_is_independent_of_cut_order(self):
        data = fixture("allocation-fanout")
        cells = data["target"]["fixed_cells"]
        placements = data["actions"][-3:]
        expected = fixture("allocation-fanout.expected")
        bundles = compare.canonical_bundles(
            expected["bundles"], expected["steps"][-1]["assignment"], cells)
        publication = compare.canonical_publication(expected, bundles, cells)
        self.assertIsNotNone(publication)
        # The second cut targets the right child in one order and the left
        # child in the other. Both receivers must read the same spill slot.
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "problem.json"
            for cuts in ([cut(0, 0, 1, 4), cut(0, 1, 2, 4)],
                         [cut(0, 0, 2, 4), cut(0, 0, 1, 4)]):
                data["actions"] = cuts + placements
                path.write_text(json.dumps(data))
                for runner in (compare.LEAN, compare.CPP):
                    with self.subTest(cuts=cuts, runner=runner):
                        status, bits, actual, report = compare.run(
                            runner, path, cells, data["actions"])
                        self.assertEqual((status, bits), ("feasible", [True] * 5))
                        self.assertEqual(actual, bundles)
                        self.assertEqual(compare.canonical_publication(report, actual, cells),
                                         publication)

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
        hotter["requirement"] = "any_location_prefer_register"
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

    def complete_fanout(self):
        self.problem = fixture("allocation-fanout")
        expected = fixture("allocation-fanout.expected")
        steps = expected["steps"]
        self.report.update(accepted=[s["accepted"] for s in steps],
                           assignment=steps[-1]["assignment"], publication=expected["publication"])

    def test_detects_changed_and_malformed_locations(self):
        self.complete_fanout()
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

    def test_publication_order_is_incidental(self):
        self.complete_fanout()
        modified = deepcopy(self.report)
        modified["publication"]["occurrences"].reverse()
        modified["publication"]["splits"][0]["moves"].reverse()
        self.compare_report(modified)

    def test_published_occurrences(self):
        self.complete_fanout()
        first, second, third = self.report["publication"]["occurrences"]
        for entries, error in (
                ([first, second], ValueError),
                ([first, second, third, first], ValueError),
                ([first, second, [["result", 99], "x0"]], ValueError),
                ([[first[0], "tstack1"], second, third], ValueError),
                ([first, [second[0], "x1"], third], AssertionError)):
            modified = deepcopy(self.report)
            modified["publication"]["occurrences"] = entries
            with self.subTest(entries=entries), self.assertRaises(error):
                self.compare_report(modified)

    def test_published_transfers(self):
        self.complete_fanout()
        for moves, error in (
                ([["x1", "xstack1"]], AssertionError),
                ([["xstack1", "x0"], ["x1", "xstack1"]], AssertionError),
                ([["t0", "tstack1"], ["x1", "xstack1"]], AssertionError),
                ([["x0", "tstack1"]], ValueError),
                ([["x0", "x0"]], ValueError),
                ([["x0", "xstack1"], ["t0", "tstack1"]], ValueError),
                ([["xstack1", "x0"], ["dstack1", "d0"]], ValueError),
                ([["x0", "xstack2"]], ValueError)):
            modified = deepcopy(self.report)
            modified["publication"]["splits"][0]["moves"] = moves
            with self.subTest(moves=moves), self.assertRaises(error):
                self.compare_report(modified)

    def test_transfer_points(self):
        self.complete_fanout()
        modified = deepcopy(self.report)
        splits = modified["publication"]["splits"]
        splits.append(splits[0])
        with self.assertRaises(ValueError):
            self.compare_report(modified)
        splits.pop()
        splits[0]["position"] = 6
        with self.assertRaisesRegex(AssertionError, "splits"):
            self.compare_report(modified)
        modified["publication"]["edges"] = [{"edge": 4, "moves": splits.pop()["moves"]}]
        with self.assertRaises(AssertionError):
            self.compare_report(modified)

    def test_publication_presence(self):
        with self.assertRaises(ValueError):
            self.compare_report(dict(self.report, publication_error="frame_offset_overflow"))
        self.complete_fanout()
        modified = deepcopy(self.report)
        del modified["publication"]
        with self.assertRaises(ValueError):
            self.compare_report(modified)
        modified["publication_error"] = "unsupported_spill_width"
        with self.assertRaises(ValueError):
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


class PublicationTests(unittest.TestCase):
    def report(self, data):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "problem.json"
            path.write_text(json.dumps(data))
            return json.loads(subprocess.check_output([compare.CPP, path]))

    def test_only_complete_partitions_publish(self):
        data = fixture("allocation-reload")
        report = self.report(data)
        self.assertNotIn("publication", report)
        self.assertNotIn("publication_error", report)
        data["live_ranges"] = []
        self.assertEqual(self.report(data)["publication"],
                         {"occurrences": [], "splits": [], "edges": []})

    def test_split_and_edge_direction(self):
        data = fixture("allocation")
        data["actions"] = fixture("allocation.reference.expected")["trace"]
        self.assertEqual(compare.compare(data), "feasible")
        pub = self.report(data)["publication"]
        self.assertEqual(pub["splits"], [{"position": 4, "moves": [["x0", "xstack0"]]}])
        self.assertEqual(pub["edges"], [{"edge": 8, "moves": [["x0", "x1"]]}])

    def test_shared_spill_keeps_access_type(self):
        pub = self.report(fixture("allocation-spill-reuse"))["publication"]
        self.assertCountEqual(pub["occurrences"], [
            [["result", 1], "xstack1"], [["result", 2], "dstack1"],
            [["result", 4], "tstack1"]])

    def test_empty_slice_spill(self):
        data = fixture("allocation-reload")
        data["actions"] = [cut(0, 0, 1, 2), cut(0, 1, 1, 4),
                           place(0, "xstack0"), place(0, {"spill": 0, "size": 8}, 1),
                           place(0, "x0", 2)]
        self.assertEqual(compare.compare(data), "feasible")
        self.assertEqual(self.report(data)["publication"]["splits"], [
            {"position": 2, "moves": [["xstack1", "xstack0"]]},
            {"position": 4, "moves": [["x0", "xstack1"]]}])
        data["target"]["fixed_cells"][0]["byte_offset"] = 2**31 - 8
        self.assertEqual(compare.compare(data), "feasible")
        self.assertEqual(self.report(data)["publication_error"], "frame_offset_overflow")

    def test_width_restriction_only_applies_to_spills(self):
        data = fixture("allocation-spill-reuse")
        data["live_ranges"] = data["live_ranges"][:1]
        data["live_ranges"][0]["type"] = "gpr32_raw"
        data["actions"] = [place(1, {"spill": 0, "size": 4})]
        self.assertEqual(compare.compare(data), "feasible")
        self.assertEqual(self.report(data)["publication_error"], "unsupported_spill_width")
        data["actions"] = [place(1, "w0")]
        self.assertEqual(self.report(data)["publication"]["occurrences"],
                         [[["result", 1], "w0"]])
