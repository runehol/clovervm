"""Compare scan validation, action acceptance, final partitions and publications."""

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


TYPES = {"gpr32_raw": ("w", 4), "gpr64_raw": ("x", 8), "gpr64_tagged": ("t", 8),
         "simd64": ("d", 8), "simd128": ("q", 16)}
SLICE_FIELDS = {"begin", "end", "incoming", "outgoing", "coverage", "requirement",
                "first_incompatible", "splittable", "rank", "weight", "location"}


TYPE_BY_PREFIX = {prefix: ty for ty, (prefix, _) in TYPES.items()}


def canonical_physical(location, ty, cells, spills=()):
    prefix, width = TYPES[ty]
    match = re.fullmatch(prefix + r"(stack)?(0|[1-9][0-9]*)", location) if isinstance(location, str) else None
    if not match:
        raise ValueError(f"invalid location for {ty}: {location}")
    index = int(match[2])
    if not match[1]:
        if index >= 64:
            raise ValueError(f"register out of range: {location}")
        # Register storage ignores taggedness and access width.
        return ("gpr" if prefix in "wxt" else "simd", index)
    if index >= len(cells):
        slot = ("spill", width, index - len(cells))
        if slot not in spills:
            raise ValueError(f"unknown stack location: {location}")
        return slot
    if cells[index]["size"] != width:
        raise ValueError(f"invalid fixed cell for {ty}: {location}")
    return ("stack", cells[index]["byte_offset"], width)


def canonical_location(location, ty, cells):
    if location is None:
        return None
    if not isinstance(location, dict):
        return canonical_physical(location, ty, cells)
    if (set(location) != {"spill", "size"} or type(location["size"]) is not int or
            location["size"] != TYPES[ty][1] or type(location["spill"]) is not int or
            not 0 <= location["spill"] < 2**64):
        raise ValueError(f"invalid spill for {ty}: {location}")
    return ("spill", location["size"], location["spill"])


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
    location = canonical_location(record["location"], ty, cells)
    requirement = record["requirement"]
    if requirement not in ("any_location", "any_register", "incompatible"):
        requirement = canonical_physical(requirement, ty, cells)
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
    return dict(record, requirement=requirement, location=location)


def anchor_key(anchor):
    if (not isinstance(anchor, list) or not anchor or
            anchor[0] not in ("result", "operand", "temporary", "clobber", "edge_argument") or
            len(anchor) != (2 if anchor[0] == "result" else 3) or
            any(type(i) is not int or i < 0 for i in anchor[1:])):
        raise ValueError(f"invalid anchor: {anchor}")
    return tuple(anchor)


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
            key = anchor_key(anchor)
            if key in seen:
                raise ValueError(f"duplicate anchor: {anchor}")
            seen.add(key)
        if not isinstance(slices, list) or not slices:
            raise ValueError("expected a nonempty partition")
        result.append(dict(bundle, slices=[canonical_slice(s, bundle["type"], cells)
                                           for s in slices]))
    # Only the order of bundles is incidental. Indices within a bundle are stable.
    return sorted(result, key=lambda bundle: bundle["anchors"][0])


def canonical_phases(groups, key, cells, spills):
    phases = {}
    for group in groups:
        if not isinstance(group, dict) or set(group) != {key, "moves"}:
            raise ValueError(f"invalid {key} transfer group: {group}")
        point = group[key]
        if (type(point) is not int or point < 0 or point in phases or
                (key == "position" and point % 2)):
            raise ValueError(f"invalid or duplicate {key}: {point}")
        moves = group["moves"]
        if not isinstance(moves, list) or not moves:
            raise ValueError(f"expected transfers at {key} {point}")
        destinations = {}
        for move in moves:
            if (not isinstance(move, list) or len(move) != 2 or
                    not all(isinstance(loc, str) and loc for loc in move)):
                raise ValueError(f"invalid transfer: {move}")
            ty = TYPE_BY_PREFIX.get(move[0][0])
            if ty is None:
                raise ValueError(f"unknown transfer type: {move}")
            dst, src = (canonical_physical(loc, ty, cells, spills) for loc in move)
            if dst == src or dst in destinations:
                raise ValueError(f"identity or duplicate destination at {key} {point}: {move}")
            # Uniqueness is by storage. Equality also requires the transfer type.
            destinations[dst] = (ty, src)
        phases[point] = destinations
    return phases


def canonical_publication(report, bundles, cells):
    fields = report.keys() & {"publication", "publication_error"}
    locations = [s["location"] for b in bundles for s in b["slices"]]
    if None in locations:
        if fields:
            raise ValueError("unexpected publication for incomplete partition")
        return None

    spills = {loc for loc in locations if loc[0] == "spill"}
    error = None
    if any(size != 8 for _, size, _ in spills):
        error = "unsupported_spill_width"
    elif spills:
        end = max((c["byte_offset"] + c["size"] for c in cells), default=0)
        base = (max(0, end) + 7) // 8 * 8
        if any(base + 8 * index >= 2**31 for _, _, index in spills):
            error = "frame_offset_overflow"
    if error:
        if fields != {"publication_error"} or report["publication_error"] != error:
            raise ValueError(f"expected publication error {error}")
        return None

    pub = report.get("publication")
    if (fields != {"publication"} or not isinstance(pub, dict) or
            set(pub) != {"occurrences", "splits", "edges"} or
            not all(isinstance(items, list) for items in pub.values())):
        raise ValueError(f"expected complete publication: {pub}")
    types = {tuple(a): b["type"] for b in bundles for a in b["anchors"]}
    occurrences = {}
    for entry in pub["occurrences"]:
        if not isinstance(entry, list) or len(entry) != 2:
            raise ValueError(f"invalid published occurrence: {entry}")
        anchor = anchor_key(entry[0])
        if anchor not in types or anchor in occurrences:
            raise ValueError(f"unexpected or duplicate published anchor: {anchor}")
        ty = types[anchor]
        occurrences[anchor] = (ty, canonical_physical(entry[1], ty, cells, spills))
    if types.keys() != occurrences.keys():
        raise ValueError(f"missing published anchors: {types.keys() - occurrences.keys()}")
    return {"occurrences": occurrences,
            "splits": canonical_phases(pub["splits"], "position", cells, spills),
            "edges": canonical_phases(pub["edges"], "edge", cells, spills)}


def run(executable, path, cells=(), actions=()):
    args = [executable, "--compact", path] if executable == LEAN else [executable, path]
    proc = subprocess.run(args, capture_output=True, text=True, timeout=15)
    if proc.returncode == 1 and not proc.stdout:
        message = proc.stderr.strip()
        prefix = executable.name + ": "
        if message.startswith(prefix) and message[len(prefix):].strip() and "\n" not in message:
            return "rejected", [], [], {}
    if proc.returncode != 0 or proc.stderr:
        raise RuntimeError(f"{executable} exited {proc.returncode}: {proc.stderr} {proc.stdout}")
    result = json.loads(proc.stdout, object_pairs_hook=unique_object)
    if not isinstance(result, dict) or type(result.get("feasible")) is not bool:
        raise ValueError(f"{executable} returned invalid feasibility: {proc.stdout}")
    status = "feasible" if result["feasible"] else "infeasible"
    accepted = result.get("accepted")
    if (not isinstance(accepted, list) or len(accepted) != len(actions) or
            any(type(bit) is not bool for bit in accepted)):
        raise ValueError(f"{executable} expected {len(actions)} acceptance bits: {accepted}")
    bundles = canonical_bundles(result.get("bundles"), result.get("assignment"), cells)
    # Even an eviction leaves the incoming slice assigned.
    placed = any(ok and "place" in action for ok, action in zip(accepted, actions))
    assigned = any(s["location"] is not None for b in bundles for s in b["slices"])
    if assigned != placed:
        raise ValueError("assigned locations disagree with accepted placements")
    if not any(ok and "split" in action for ok, action in zip(accepted, actions)):
        for bundle in bundles:
            slices = bundle["slices"]
            if len(slices) != 1 or slices[0]["incoming"] is not None or slices[0]["outgoing"] is not None:
                raise ValueError("expected an unsplit initial partition")
    return status, accepted, bundles, result


def compare_actions(problem):
    actions = problem.get("actions", [])
    if not isinstance(actions, list):
        actions = []
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "problem.json"
        path.write_text(json.dumps(problem))
        # Let the two decoders decide whether a malformed target is rejected.
        target = problem.get("target")
        cells = target.get("fixed_cells", []) if isinstance(target, dict) else []
        lean_status, lean_bits, lean, lean_report = run(LEAN, path, cells, actions)
        cpp_status, cpp_bits, cpp, cpp_report = run(CPP, path, cells, actions)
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
    if cpp_status != "rejected":
        expected = canonical_publication(lean_report, lean, cells)
        actual = canonical_publication(cpp_report, cpp, cells)
        if expected is not None:
            for section, entries in expected.items():
                for key in entries.keys() | actual[section].keys():
                    left, right = actual[section].get(key), entries.get(key)
                    if left != right:
                        raise AssertionError(f"{section} {key}: C++ {left}, Lean {right}")
    return cpp_status, cpp_bits


def compare(problem):
    return compare_actions(problem)[0]


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("fixtures", nargs="+", type=Path)
    for fixture_path in parser.parse_args().fixtures:
        print(fixture_path, compare(json.loads(fixture_path.read_text(), object_pairs_hook=unique_object)))
