"""Compare scan validation on the problem portion of an allocator fixture."""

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


def run(executable, path):
    proc = subprocess.run([executable, path], capture_output=True, text=True, timeout=15)
    if proc.returncode == 1 and not proc.stdout:
        message = proc.stderr.strip()
        prefix = executable.name + ": "
        if message.startswith(prefix) and message[len(prefix):].strip() and "\n" not in message:
            return "rejected"
    if proc.returncode != 0 or proc.stderr:
        raise RuntimeError(f"{executable} exited {proc.returncode}: {proc.stderr} {proc.stdout}")
    result = json.loads(proc.stdout, object_pairs_hook=unique_object)
    if not isinstance(result, dict) or type(result.get("feasible")) is not bool:
        raise ValueError(f"{executable} returned invalid feasibility: {proc.stdout}")
    return "feasible" if result["feasible"] else "infeasible"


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
    return cpp


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("fixtures", nargs="+", type=Path)
    for fixture_path in parser.parse_args().fixtures:
        print(fixture_path, compare(json.loads(fixture_path.read_text(), object_pairs_hook=unique_object)))
