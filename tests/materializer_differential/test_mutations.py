"""Each single-output mutation must survive validation and fail graph comparison."""

from contextlib import contextmanager
from dataclasses import replace
import json
import tempfile
import unittest

from compare import CPP, FIXTURES, LEAN, GraphMismatch, compare_results, run_runner


class MutationTests(unittest.TestCase):
    @contextmanager
    def mutate(self, fixture):
        path = FIXTURES / f"{fixture}.json"
        data = path.read_bytes()
        cpp = run_runner(CPP, path, 15)
        lean = run_runner(LEAN, path, 15)
        # A baseline failure is a real discrepancy. Keep its replay artifacts.
        compare_results(data, cpp=cpp, lean=lean)
        graph = json.loads(cpp.stdout)
        yield graph["blocks"]

        # No hand-written expectation here. Only the unchanged Lean result
        # can expose a difference in the mutated C++ graph.
        changed = replace(cpp, stdout=json.dumps(graph).encode())
        with tempfile.TemporaryDirectory(prefix="materializer-mutation-") as temp:
            with self.assertRaises(GraphMismatch) as caught:
                compare_results(data, cpp=changed, lean=lean, failure_dir=temp)
            artifact = caught.exception.artifact_dir
            report = json.loads((artifact / "run.json").read_bytes())
            self.assertEqual(report["outcome"], "mismatch")
            for name in ("cpp", "lean"):
                self.assertEqual(report["runners"][name]["status"], "success")
            self.assertEqual((artifact / "input.json").read_bytes(), data)
            self.assertEqual((artifact / "lean.stdout").read_bytes(), lean.stdout)
            self.assertEqual((artifact / "cpp.stdout").read_bytes(), changed.stdout)

    def test_swap_branch_targets(self):
        with self.mutate("mixed_classes") as blocks:
            term = blocks[0]["terminator"]
            term["true"], term["false"] = term["false"], term["true"]

    def test_redirect_helper(self):
        with self.mutate("self_edge") as blocks:
            blocks[2]["terminator"]["target"] = blocks[0]["id"]

    def test_add_unreferenced_helper(self):
        with self.mutate("example") as blocks:
            blocks.append(dict(blocks[-1], id=[0, "false"]))

    def test_reorder_commuting_moves(self):
        with self.mutate("first_appearance") as blocks:
            blocks[0]["body"].reverse()

    def test_delete_cycle_save(self):
        with self.mutate("register_stack_cycle") as blocks:
            del blocks[0]["body"][0]

    def test_change_scratch_role(self):
        with self.mutate("stack_swap") as blocks:
            blocks[0]["body"][0][1] = "dtemporary"

    def test_change_stack_slot(self):
        with self.mutate("blocked_register") as blocks:
            blocks[0]["body"][1][2] = "xstack1"

    def test_substitute_other_area_at_same_offset(self):
        with self.mutate("alias_reuse") as blocks:
            blocks[0]["body"][0][2] = "xstack0"

    def test_regroup_mixed_cycle_by_class(self):
        with self.mutate("mixed_cycle") as blocks:
            blocks[1]["body"].sort(key=lambda copy: copy[1][0])

    def test_save_with_writer_type(self):
        with self.mutate("mixed_cycle") as blocks:
            blocks[1]["body"][0] = ["load", "xsaved", "xstack0"]

    def test_move_store_across_original(self):
        with self.mutate("slot_reuse") as blocks:
            body = blocks[0]["body"]
            body[0], body[1] = body[1], body[0]

    def test_drop_simd_copies(self):
        with self.mutate("mixed_classes") as blocks:
            helper = blocks[2]
            helper["body"] = [copy for copy in helper["body"] if not copy[1].startswith("d")]

    def test_substitute_branch_identity(self):
        with self.mutate("self_edge") as blocks:
            blocks[1]["terminator"]["id"] = blocks[0]["terminator"]["id"]


if __name__ == "__main__":
    unittest.main()
