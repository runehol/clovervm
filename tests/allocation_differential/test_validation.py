"""Differential checks for well-formedness and register capacity."""

import json
import subprocess
import unittest
from unittest.mock import patch

import compare


def fixture(name="allocation"):
    return json.loads((compare.FIXTURES / (name + ".json")).read_text())


class ValidationTests(unittest.TestCase):
    def test_shared_problems(self):
        for name in ("allocation", "allocation-reversed", "allocation-actions",
                     "allocation-fanout", "allocation-reload", "allocation-spill-reuse",
                     "allocation-unknown-bundle", "allocation-blocked", "allocation-duplicate-anchor"):
            expected = {"allocation-blocked": "infeasible",
                        "allocation-duplicate-anchor": "rejected"}.get(name, "feasible")
            with self.subTest(name=name):
                problem = fixture(name)
                # Test the scan independently of any placement or invalid action.
                problem.pop("actions", None)
                self.assertEqual(compare.compare(problem), expected)

    def test_capacity(self):
        # Early operand, Late result and a temporary spanning both phases.
        problem = fixture("allocation-blocked")
        pool = problem["target"]["gpr"]
        operand = problem["live_ranges"][0]["occurrences"][1]
        result = problem["live_ranges"][1]["occurrences"][0]
        temporary = problem["live_ranges"][2]["occurrences"][0]
        pool["allocatable"] = [0, 1]
        self.assertEqual(compare.compare(problem), "feasible")
        operand["requirement"] = "x0"
        result["requirement"] = "x1"
        self.assertEqual(compare.compare(problem), "infeasible")
        result["requirement"] = "x0"
        self.assertEqual(compare.compare(problem), "feasible")
        temporary["requirement"] = "x0"
        self.assertEqual(compare.compare(problem), "infeasible")
        temporary["requirement"] = "x16"
        self.assertEqual(compare.compare(problem), "rejected")

    def test_connections(self):
        problem = fixture()
        edges = problem["connections"]
        for bad in (["block_edge", ["edge_argument", 7, 1], ["result", 12]],
                    ["block_edge", ["operand", 13, 0], ["result", 12]],
                    ["same_as_input", ["operand", 13, 0], ["result", 12]],
                    edges[0], edges[2]):
            with self.subTest(connection=bad):
                self.assertEqual(compare.compare(dict(problem, connections=edges + [bad])), "rejected")
        problem["live_ranges"][0]["type"] = "gpr64_tagged"
        problem["live_ranges"][0]["occurrences"][0]["requirement"] = "tstack0"
        self.assertEqual(compare.compare(problem), "rejected")

    def test_stack_clobber(self):
        problem = fixture("allocation-blocked")
        problem["target"]["fixed_cells"] = [
            {"kind": "outgoing_call_argument", "byte_offset": 32, "size": 8},
            {"kind": "incoming_parameter", "byte_offset": 32, "size": 8},
        ]
        value, reservation, _ = problem["live_ranges"]
        problem["live_ranges"] = [value, reservation]
        operand = value["occurrences"][1]
        operand["requirement"] = "xstack0"
        clobber, = reservation["occurrences"]
        clobber.update(anchor=["clobber", 1, 0], requirement="xstack0")
        self.assertEqual(compare.compare(problem), "feasible")
        operand["position"] = 3
        self.assertEqual(compare.compare(problem), "infeasible")
        operand["requirement"] = "xstack1"
        self.assertEqual(compare.compare(problem), "feasible")

        clobber["position"] = 2
        self.assertEqual(compare.compare(problem), "rejected")
        clobber["anchor"] = ["temporary", 1, 0]
        self.assertEqual(compare.compare(problem), "rejected")
        clobber.update(position=3, anchor=["clobber", 1, 0])
        reservation["occurrences"].append(
            dict(operand, position=4, anchor=["operand", 2, 0], requirement="any_location"))
        self.assertEqual(compare.compare(problem), "rejected")

    def test_fixed_cells(self):
        problem = fixture()
        cells = problem["target"]["fixed_cells"]
        cells.append({"kind": "incoming_parameter", "size": 8, "byte_offset": -4})
        self.assertEqual(compare.compare(problem), "feasible")
        problem["live_ranges"][2]["occurrences"][1]["requirement"] = "xstack1"
        self.assertEqual(compare.compare(problem), "rejected")
        cells[1]["kind"] = "outgoing_call_argument"
        self.assertEqual(compare.compare(problem), "feasible")
        cells[1]["byte_offset"] = -8
        self.assertEqual(compare.compare(problem), "feasible")
        cells[1]["kind"] = "incoming_parameter"
        self.assertEqual(compare.compare(problem), "feasible")
        cells[1]["kind"] = "spill_slot"
        self.assertEqual(compare.compare(problem), "rejected")

    def test_bounds(self):
        problem = fixture()
        definition, use = problem["live_ranges"][0]["occurrences"]
        for owner, expected in ((2**32 - 1, "feasible"), (2**32, "rejected")):
            with self.subTest(owner=owner):
                definition["anchor"][1] = owner
                self.assertEqual(compare.compare(problem), expected)
                definition["anchor"][1] = 10
                use["anchor"][1] = owner
                problem["connections"][0][1][1] = owner
                self.assertEqual(compare.compare(problem), expected)
        problem = fixture("allocation-reload")
        definition, use = problem["live_ranges"][0]["occurrences"]
        definition["position"] = 2**64 - 5
        use["anchor"][2] = 2**64 - 1
        use["position"] = 2**64 - 3
        self.assertEqual(compare.compare(problem), "feasible")
        use["position"] += 1
        self.assertEqual(compare.compare(problem), "rejected")
        definition["position"] = 1
        use["position"] = 4
        use["anchor"][2] += 1
        self.assertEqual(compare.compare(problem), "rejected")

    def test_index_budget(self):
        problem = fixture("allocation-reload")
        use = problem["live_ranges"][0]["occurrences"][1]
        for position, expected in ((2**32 - 4, "feasible"), (2**32 - 3, "rejected"),
                                   (2**64 - 3, "rejected")):
            with self.subTest(position=position):
                use["position"] = position
                self.assertEqual(compare.compare(problem), expected)


class RunnerTests(unittest.TestCase):
    @patch("compare.subprocess.run")
    def test_failures_are_not_rejections(self, run):
        for code, out, err in ((-6, "", ""), (1, "", ""), (1, "", "unexpected failure"),
                               (2, "", "allocator_cpp: cannot open input file"),
                               (0, "{}", ""), (0, "broken", ""), (0, '{"feasible": 1}', ""),
                               (0, '{"feasible": true, "feasible": false}', "")):
            with self.subTest(code=code, out=out, err=err):
                run.return_value = subprocess.CompletedProcess([], code, out, err)
                with self.assertRaises((RuntimeError, ValueError)):
                    compare.run(compare.CPP, "problem.json")
        run.side_effect = subprocess.TimeoutExpired("runner", 15)
        with self.assertRaises(subprocess.TimeoutExpired):
            compare.run(compare.CPP, "problem.json")
