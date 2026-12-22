#!/usr/bin/env python3
"""Compare the symbolic CFGs emitted by the C++ and Lean materializers."""

import argparse
from dataclasses import dataclass, replace
import difflib
import json
import math
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[2]
FIXTURES = Path(__file__).with_name("fixtures")
CPP = Path(os.environ.get("MATERIALIZER_CPP",
                          ROOT / "build-debug/tests/materializer_differential/materializer_cpp"))
LEAN = ROOT / "proofs/jit/.lake/build/bin/materializer_lean"
FAILURES = "materializer-differential-failures"


class ComparisonFailure(AssertionError):
    def __init__(self, message, artifact_dir):
        self.artifact_dir = artifact_dir
        super().__init__(f"{message}. Reproduction: {artifact_dir}")


class GraphMismatch(ComparisonFailure):
    """Both runners emitted graphs, but a comparison failed."""


class RunnerFailure(ComparisonFailure):
    """A runner failed to produce a valid result."""


def _object(pairs):
    result = dict(pairs)
    if len(pairs) != len(result):
        raise ValueError("duplicate JSON member")
    return result


def _require(condition, message):
    if not condition:
        raise ValueError(message)


def _valid_id(value):
    return type(value) is int and 0 <= value < (1 << 64)


def _block_id(value):
    if _valid_id(value):
        return value
    _require(isinstance(value, list) and len(value) == 2 and _valid_id(value[0])
             and value[1] in ("unconditional", "true", "false"), f"invalid block ID {value!r}")
    return tuple(value)


REGISTER = re.compile(r"[xd](?:saved|temporary|[0-9]|[1-5][0-9]|6[0-3])")
STACK = re.compile(r"[xd]stack(?:0|[1-9][0-9]*)")
OPERANDS = {"mov": (REGISTER, REGISTER), "load": (REGISTER, STACK), "store": (STACK, REGISTER)}
TARGETS = {"terminal": (), "unconditional_branch": ("target",), "conditional_branch": ("true", "false")}


def _validate_item(item, helper):
    _require(isinstance(item, list) and item, "expected body instruction")
    if item[0] == "original":
        _require(not helper and len(item) == 2 and _valid_id(item[1]), "invalid original instruction")
        return
    _require(len(item) == 3 and all(isinstance(x, str) for x in item), "invalid copy")
    op, dst, src = item
    _require(op in OPERANDS, f"unknown copy opcode {op!r}")
    destination, source = OPERANDS[op]
    _require(destination.fullmatch(dst) and source.fullmatch(src) and dst[0] == src[0],
             f"invalid copy operands {item!r}")


def validate_graph(graph):
    """Check the wire format without deriving any expected transfers or routes."""
    _require(isinstance(graph, dict) and graph.keys() == {"blocks"}, "expected blocks object")
    _require(isinstance(graph["blocks"], list) and graph["blocks"], "expected nonempty block list")
    ids = set()
    references = set()
    for block in graph["blocks"]:
        _require(isinstance(block, dict) and block.keys() == {"id", "body", "terminator"},
                 "invalid block fields")
        identity = _block_id(block["id"])
        _require(identity not in ids, f"duplicate block ID {identity}")
        ids.add(identity)
        helper = isinstance(identity, tuple)
        if helper:
            references.add(identity[0])
        body = block["body"]
        _require(isinstance(body, list), "expected body array")
        for item in body:
            _validate_item(item, helper)
        term = block["terminator"]
        _require(isinstance(term, dict) and isinstance(term.get("kind"), str)
                 and term["kind"] in TARGETS, "unknown terminator")
        targets = TARGETS[term["kind"]]
        fields = {"kind", *targets}
        if helper:
            _require(term["kind"] == "unconditional_branch" and _valid_id(term.get("target")),
                     "expected helper branch to an original block")
        else:
            fields.add("id")
            _require(_valid_id(term.get("id")), "invalid terminator ID")
        _require(term.keys() == fields, "invalid terminator fields")
        references.update(_block_id(term[key]) for key in targets)
    _require(references <= ids, f"unresolved blocks {references - ids}")


def canonical(graph):
    validate_graph(graph)
    # Only object keys are reordered. Array order includes copy and arm placement.
    return json.dumps(graph, sort_keys=True, indent=2, allow_nan=False) + "\n"


@dataclass
class RunResult:
    command: list[str]
    status: str
    stdout: bytes = b""
    stderr: bytes = b""
    returncode: int | None = None
    error: str | None = None


def run_runner(executable, path, timeout):
    command = [str(Path(executable).resolve()), str(path)]
    try:
        process = subprocess.run(command, capture_output=True, timeout=timeout)
    except subprocess.TimeoutExpired as exc:
        return RunResult(command, "timeout", exc.stdout or b"", exc.stderr or b"")
    except OSError as exc:
        return RunResult(command, "launch_error", error=str(exc))
    run = RunResult(command, "success", process.stdout, process.stderr, process.returncode)
    if process.returncode:
        run.status = "crashed" if process.returncode < 0 else "rejected"
    elif process.stderr:
        run.status = "unexpected_stderr"
    return run


def preserve_failure(directory, data, runs, expected, timeout, outcome, differences):
    directory = Path(directory).resolve()
    directory.mkdir(parents=True, exist_ok=True)
    artifact = Path(tempfile.mkdtemp(prefix="failure-", dir=directory))
    path = artifact / "input.json"
    path.write_bytes(data)
    if expected is not None:
        (artifact / "expected.json").write_text(expected, encoding="utf-8")
    report = {"outcome": outcome, "timeout": timeout, "runners": {}}
    for name, run in runs.items():
        (artifact / f"{name}.stdout").write_bytes(run.stdout)
        (artifact / f"{name}.stderr").write_bytes(run.stderr)
        report["runners"][name] = {
            "command": [run.command[0], str(path)], "status": run.status,
            "returncode": run.returncode, "error": run.error,
        }
    (artifact / "run.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    if differences:
        (artifact / "difference.diff").write_text("".join(differences), encoding="utf-8")
    return artifact


def assert_equivalent(fixture, *, cpp=CPP, lean=LEAN, expected=None, timeout=15, failure_dir=FAILURES):
    """Compare a generated fixture or exact input bytes and return the agreed graph."""
    if not math.isfinite(timeout) or timeout <= 0:
        raise ValueError("timeout must be finite and positive")
    data = fixture if isinstance(fixture, bytes) else json.dumps(fixture, allow_nan=False).encode()
    with tempfile.TemporaryDirectory(prefix="materializer-compare-") as temp:
        path = Path(temp) / "input.json"
        path.write_bytes(data)
        cpp_run = run_runner(cpp, path, timeout)
        lean_run = run_runner(lean, path, timeout)
    return compare_results(data, cpp=cpp_run, lean=lean_run, expected=expected,
                           timeout=timeout, failure_dir=failure_dir)


def compare_results(data, *, cpp, lean, expected=None, timeout=15, failure_dir=FAILURES):
    """Validate and compare captured output, preserving the exact bytes used for comparison."""
    reference = canonical(expected) if expected is not None else None
    runs = {"cpp": cpp, "lean": lean}
    graphs = {}
    parsed = {}
    for name, run in runs.items():
        if run.status == "success":
            try:
                parsed[name] = json.loads(run.stdout, object_pairs_hook=_object)
                graphs[name] = canonical(parsed[name])
            except (ValueError, RecursionError) as exc:
                runs[name] = replace(run, status="invalid_output", error=str(exc))
    failures = [f"{name}: {run.status}" for name, run in runs.items() if run.status != "success"]
    if failures:
        artifact = preserve_failure(failure_dir, data, runs, reference, timeout, "runner_failure", [])
        raise RunnerFailure(", ".join(failures), artifact)

    comparisons = [("lean", "cpp")]
    if reference is not None:
        graphs["expected"] = reference
        comparisons.extend([("expected", "cpp"), ("expected", "lean")])
    differences = []
    mismatches = []
    for left, right in comparisons:
        if graphs[left] != graphs[right]:
            mismatches.append(f"{left} vs {right}")
            differences.extend(difflib.unified_diff(
                graphs[left].splitlines(keepends=True), graphs[right].splitlines(keepends=True),
                fromfile=left, tofile=right))
    if mismatches:
        artifact = preserve_failure(failure_dir, data, runs, reference, timeout, "mismatch", differences)
        raise GraphMismatch("different graphs: " + ", ".join(mismatches), artifact)
    return parsed["lean"]


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cpp", type=Path, default=CPP)
    parser.add_argument("--lean", type=Path, default=LEAN)
    parser.add_argument("--timeout", type=float, default=15)
    parser.add_argument("--failure-dir", type=Path, default=FAILURES)
    parser.add_argument("--expected", type=Path)
    parser.add_argument("file", type=Path)
    args = parser.parse_args(argv)
    try:
        expected = None
        if args.expected:
            expected = json.loads(args.expected.read_bytes(), object_pairs_hook=_object)
            validate_graph(expected)
        assert_equivalent(args.file.read_bytes(), cpp=args.cpp, lean=args.lean,
                          expected=expected, timeout=args.timeout, failure_dir=args.failure_dir)
    except GraphMismatch as exc:
        print(exc, file=sys.stderr)
        return 1
    except (RunnerFailure, OSError, ValueError) as exc:
        print(exc, file=sys.stderr)
        return 2
    print("Materializer graphs match.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
