"""Compare scan validation and packed bundles before assignment actions."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[2]
FIXTURES = ROOT / "proofs/jit/fixtures"
CPP = Path(os.environ.get("ALLOCATOR_CPP",
                          ROOT / "build-debug/tests/allocation_differential/allocator_cpp"))
LEAN = ROOT / "proofs/jit/.lake/build/bin/allocator_lean"


def unique_object(pairs):
    result = dict(pairs)
    if len(result) != len(pairs):
        raise ValueError("duplicate JSON field")
    return result


def canonical_bundles(bundles, assignment):
    if not isinstance(bundles, list):
        raise ValueError("expected a bundle list")
    if not isinstance(assignment, list) or len(assignment) != len(bundles):
        raise ValueError("expected one initial assignment per bundle")
    seen = set()
    result = []
    for bundle, slices in zip(bundles, assignment):
        if not isinstance(bundle, dict) or set(bundle) != {"type", "anchors"}:
            raise ValueError(f"invalid bundle: {bundle}")
        if bundle["type"] not in ("gpr32", "gpr64", "tagged_gpr64", "simd64", "simd128"):
            raise ValueError(f"invalid allocation type: {bundle}")
        anchors = bundle["anchors"]
        if not isinstance(anchors, list) or not anchors:
            raise ValueError(f"missing bundle anchors: {bundle}")
        for anchor in anchors:
            if (not isinstance(anchor, list) or not anchor or
                    anchor[0] not in ("result", "operand", "temporary", "clobber", "edge_argument") or
                    len(anchor) != (2 if anchor[0] == "result" else 3) or
                    any(type(i) is not int or i < 0 for i in anchor[1:])):
                raise ValueError(f"invalid anchor: {anchor}")
            key = tuple(anchor)
            if key in seen:
                raise ValueError(f"duplicate anchor: {anchor}")
            seen.add(key)
        if not isinstance(slices, list) or len(slices) != 1 or not isinstance(slices[0], dict):
            raise ValueError("expected one initial slice per bundle")
        coverage = slices[0].get("coverage")
        if not isinstance(coverage, list) or not coverage:
            raise ValueError("missing initial slice coverage")
        for interval in coverage:
            if (not isinstance(interval, list) or len(interval) != 2 or
                    any(type(x) is not int or x < 0 for x in interval) or
                    interval[0] >= interval[1]):
                raise ValueError(f"invalid interval: {interval}")
        result.append(dict(bundle, coverage=coverage))
    # Only the order of bundles is incidental. Indices within a bundle are stable.
    return sorted(result, key=lambda bundle: bundle["anchors"][0])


def run(executable, path):
    proc = subprocess.run([executable, path], capture_output=True, text=True, timeout=15)
    if proc.returncode == 1 and not proc.stdout:
        message = proc.stderr.strip()
        prefix = executable.name + ": "
        if message.startswith(prefix) and message[len(prefix):].strip() and "\n" not in message:
            return "rejected", None
    if proc.returncode != 0 or proc.stderr:
        raise RuntimeError(f"{executable} exited {proc.returncode}: {proc.stderr} {proc.stdout}")
    result = json.loads(proc.stdout, object_pairs_hook=unique_object)
    if not isinstance(result, dict) or type(result.get("feasible")) is not bool:
        raise ValueError(f"{executable} returned invalid feasibility: {proc.stdout}")
    status = "feasible" if result["feasible"] else "infeasible"
    return status, canonical_bundles(result.get("bundles"), result.get("assignment"))


def compare(fixture):
    # Actions can fail independently of the scan (e.g. an unknown bundle).
    problem = fixture.copy()
    problem.pop("actions", None)
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "problem.json"
        path.write_text(json.dumps(problem))
        lean = run(LEAN, path)
        cpp = run(CPP, path)
    if cpp != lean:
        raise AssertionError(f"C++ {cpp}, Lean {lean}: {problem}")
    return cpp[0]


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("fixtures", nargs="+", type=Path)
    for fixture_path in parser.parse_args().fixtures:
        print(fixture_path, compare(json.loads(fixture_path.read_text(), object_pairs_hook=unique_object)))
