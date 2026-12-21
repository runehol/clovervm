#!/usr/bin/env python3
"""Run bounded materializer differential comparisons and report observed coverage."""

import argparse
import json
import math
from pathlib import Path
import platform
import sys

import hypothesis
from hypothesis import Phase, given, seed as hypothesis_seed, settings
from hypothesis.errors import HypothesisException

from compare import CPP, FAILURES, LEAN, ComparisonFailure, GraphMismatch, RunnerFailure, assert_equivalent
from strategies import valid_fixtures


def _swap(sequence):
    if len(sequence) == 1 and len(sequence[0]) == 2:
        (a, b), (c, d) = sequence[0]
        if a != b and a == d and b == c:
            return frozenset((a, b))
    return None


def coverage(fixture, result):
    """Each flag counts a fixture at most once, after both outputs agree."""
    helpers = {tuple(b["id"]) for b in result["blocks"] if isinstance(b["id"], list)}
    copies = [item for b in result["blocks"] for item in b["body"] if item[0] != "original"]
    # A direct arm alone could just have been empty. Require two inverse
    # nontrivial swaps across the exit/edge boundary as well.
    cancelled = False
    for block in fixture["blocks"]:
        term = block["terminator"]
        swap = _swap(term.get("exit", []))
        if swap:
            arms = (("unconditional", term),) if "target" in term else (
                ("true", term["true"]), ("false", term["false"]))
            for arm, edge in arms:
                if _swap(edge["transfers"]) == swap and (block["id"], arm) not in helpers:
                    cancelled = True
    return {
        "cycle_save": any(dst.endswith("saved") for _, dst, _ in copies),
        "helper": bool(helpers),
        "stack_copy": any(op in ("load", "store") for op, _, _ in copies),
        "cancelled_swap": cancelled,
        "both_classes": {dst[0] for _, dst, _ in copies} == {"x", "v"},
    }


def run_campaign(*, cpp=CPP, lean=LEAN, examples=100, seed=None, timeout=15,
                 failure_dir=FAILURES, max_blocks=5, max_body=4, max_phases=3, max_assignments=6):
    if examples < 1 or not math.isfinite(timeout) or timeout <= 0:
        raise ValueError("need a positive example count and a finite positive timeout")
    bounds = dict(max_blocks=max_blocks, max_body=max_body,
                  max_phases=max_phases, max_assignments=max_assignments)
    options = settings(max_examples=examples, deadline=None, report_multiple_bugs=False,
                       phases=(Phase.reuse, Phase.generate))
    report = {
        "examples": examples, "bounds": bounds, "seed": seed, "comparisons": 0, "coverage": {},
        "phases": [phase.name for phase in options.phases],
        "python_version": platform.python_version(), "hypothesis_version": hypothesis.__version__,
    }

    @options
    @given(fixture=valid_fixtures(**bounds))
    def compare(fixture):
        report["comparisons"] += 1
        try:
            result = assert_equivalent(fixture, cpp=cpp, lean=lean, timeout=timeout, failure_dir=failure_dir)
        except ComparisonFailure as exc:
            path = exc.artifact_dir / "run.json"
            replay = json.loads(path.read_bytes())
            replay["campaign"] = report
            path.write_text(json.dumps(replay, indent=2) + "\n", encoding="utf-8")
            raise
        counts = report["coverage"]
        for name, present in coverage(fixture, result).items():
            counts[name] = counts.get(name, 0) + int(present)

    if seed is not None:
        compare = hypothesis_seed(seed)(compare)
    compare()
    return report


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cpp", type=Path, default=CPP)
    parser.add_argument("--lean", type=Path, default=LEAN)
    parser.add_argument("--failure-dir", type=Path, default=FAILURES)
    parser.add_argument("--timeout", type=float, default=15)
    parser.add_argument("--examples", type=int, default=100)
    parser.add_argument("--seed", type=int)
    parser.add_argument("--max-blocks", type=int, default=5)
    parser.add_argument("--max-body", type=int, default=4)
    parser.add_argument("--max-phases", type=int, default=3)
    parser.add_argument("--max-assignments", type=int, default=6)
    args = parser.parse_args(argv)
    try:
        report = run_campaign(**vars(args))
    except GraphMismatch as exc:
        print(exc, file=sys.stderr)
        return 1
    except (RunnerFailure, HypothesisException, OSError, ValueError) as exc:
        print(exc, file=sys.stderr)
        return 2
    print(json.dumps(report, sort_keys=True))
    return 0


if __name__ == "__main__":
    sys.exit(main())
