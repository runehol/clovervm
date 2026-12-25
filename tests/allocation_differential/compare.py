"""Compare scan validation, split acceptance and final allocation partitions."""

import argparse
import json
import os
import re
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


TYPES = {"gpr32": ("w", 4), "gpr64": ("x", 8), "tagged_gpr64": ("t", 8),
         "simd64": ("d", 8), "simd128": ("q", 16)}
SLICE_FIELDS = {"begin", "end", "incoming", "outgoing", "coverage", "requirement",
                "first_incompatible", "splittable", "rank", "weight", "location"}


def canonical_requirement(req, ty, cells):
    if req in ("any_location", "any_register", "incompatible"):
        return req
    prefix, width = TYPES[ty]
    match = re.fullmatch(prefix + r"(stack)?(0|[1-9][0-9]*)", req) if isinstance(req, str) else None
    if not match:
        raise ValueError(f"invalid requirement for {ty}: {req}")
    index = int(match[2])
    if not match[1]:
        return req
    if index >= len(cells) or cells[index]["size"] != width:
        raise ValueError(f"invalid fixed cell for {ty}: {req}")
    return ("stack", cells[index]["byte_offset"], width)


def canonical_slice(record, ty, cells):
    if not isinstance(record, dict) or set(record) != SLICE_FIELDS:
        raise ValueError(f"unexpected slice fields: {record}")
    for field in ("begin", "end", "rank", "weight"):
        if type(record[field]) is not int or record[field] < 0:
            raise ValueError(f"invalid {field}: {record[field]}")
    if type(record["splittable"]) is not bool:
        raise ValueError("expected boolean splittability")
    for field in ("incoming", "outgoing"):
        point = record[field]
        if point is not None and (type(point) is not int or point < 0 or point % 2):
            raise ValueError(f"invalid {field}: {point}")
    if record["location"] is not None:
        raise ValueError("split-only actions must leave slices unassigned")
    requirement = canonical_requirement(record["requirement"], ty, cells)
    conflict = record["first_incompatible"]
    if requirement == "incompatible":
        if type(conflict) is not int or conflict < 0:
            raise ValueError("missing incompatible occurrence index")
    elif conflict is not None:
        raise ValueError("unexpected incompatible occurrence index")
    coverage = record["coverage"]
    if not isinstance(coverage, list) or not coverage:
        raise ValueError("missing slice coverage")
    for interval in coverage:
        if (not isinstance(interval, list) or len(interval) != 2 or
                any(type(x) is not int or x < 0 for x in interval) or
                interval[0] >= interval[1]):
            raise ValueError(f"invalid interval: {interval}")
    return dict(record, requirement=requirement)


def canonical_bundles(bundles, assignment, cells):
    if not isinstance(bundles, list):
        raise ValueError("expected a bundle list")
    if not isinstance(assignment, list) or len(assignment) != len(bundles):
        raise ValueError("expected one partition per bundle")
    seen = set()
    result = []
    for bundle, slices in zip(bundles, assignment):
        if not isinstance(bundle, dict) or set(bundle) != {"type", "anchors"}:
            raise ValueError(f"invalid bundle: {bundle}")
        if not isinstance(bundle["type"], str) or bundle["type"] not in TYPES:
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
        if not isinstance(slices, list) or not slices:
            raise ValueError("expected a nonempty partition")
        result.append(dict(bundle, slices=[canonical_slice(s, bundle["type"], cells)
                                           for s in slices]))
    # Only the order of bundles is incidental. Indices within a bundle are stable.
    return sorted(result, key=lambda bundle: bundle["anchors"][0])


def run(executable, path, cells=(), attempts=0):
    args = [executable, "--compact", path] if executable == LEAN else [executable, path]
    proc = subprocess.run(args, capture_output=True, text=True, timeout=15)
    if proc.returncode == 1 and not proc.stdout:
        message = proc.stderr.strip()
        prefix = executable.name + ": "
        if message.startswith(prefix) and message[len(prefix):].strip() and "\n" not in message:
            return "rejected", [], []
    if proc.returncode != 0 or proc.stderr:
        raise RuntimeError(f"{executable} exited {proc.returncode}: {proc.stderr} {proc.stdout}")
    result = json.loads(proc.stdout, object_pairs_hook=unique_object)
    if not isinstance(result, dict) or type(result.get("feasible")) is not bool:
        raise ValueError(f"{executable} returned invalid feasibility: {proc.stdout}")
    status = "feasible" if result["feasible"] else "infeasible"
    accepted = result.get("accepted")
    if (not isinstance(accepted, list) or len(accepted) != attempts or
            any(type(bit) is not bool for bit in accepted)):
        raise ValueError(f"{executable} expected {attempts} acceptance bits: {accepted}")
    bundles = canonical_bundles(result.get("bundles"), result.get("assignment"), cells)
    if not any(accepted):
        for bundle in bundles:
            slices = bundle["slices"]
            if len(slices) != 1 or slices[0]["incoming"] is not None or slices[0]["outgoing"] is not None:
                raise ValueError("expected an unsplit initial partition")
    return status, accepted, bundles


def compare_actions(problem):
    actions = problem.get("actions", [])
    attempts = len(actions) if isinstance(actions, list) else 0
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "problem.json"
        path.write_text(json.dumps(problem))
        # Let the two decoders decide whether a malformed target is rejected.
        target = problem.get("target")
        cells = target.get("fixed_cells", []) if isinstance(target, dict) else []
        lean_status, lean_bits, lean = run(LEAN, path, cells, attempts)
        cpp_status, cpp_bits, cpp = run(CPP, path, cells, attempts)
    if cpp_status != lean_status:
        raise AssertionError(f"C++ {cpp_status}, Lean {lean_status}: {problem}")
    for i, (actual, expected) in enumerate(zip(cpp_bits, lean_bits)):
        if actual != expected:
            raise AssertionError(f"action {i}: C++ {actual}, Lean {expected}: {actions[i]}")
    if len(cpp) != len(lean):
        raise AssertionError(f"bundle count: C++ {len(cpp)}, Lean {len(lean)}")
    for i, (actual, expected) in enumerate(zip(cpp, lean)):
        if actual != expected:
            raise AssertionError(f"bundle {i}: C++ {actual}, Lean {expected}")
    return cpp_status, cpp_bits


def compare(problem):
    return compare_actions(problem)[0]


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("fixtures", nargs="+", type=Path)
    for fixture_path in parser.parse_args().fixtures:
        print(fixture_path, compare(json.loads(fixture_path.read_text(), object_pairs_hook=unique_object)))
