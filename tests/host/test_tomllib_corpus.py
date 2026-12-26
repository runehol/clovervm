"""Check CloverVM tomllib with CPython 3.14.10 data and toml-test v2.2.0."""

import argparse
from collections import Counter
import datetime
import inspect
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import tomllib


ROOT = Path(__file__).resolve().parents[2]
DATE_TYPES = {"datetime", "datetime-local", "date-local", "time-local"}

# Keep the data types in the comparison, including float vs int and signed zero.
def fingerprint(value):
    if isinstance(value, dict):
        result = {}
        for name in value:
            result[name] = fingerprint(value[name])
        return result
    if isinstance(value, list):
        result = []
        for item in value:
            result.append(fingerprint(item))
        return result
    if isinstance(value, float):
        return ["float", value.hex()]
    if isinstance(value, bool):
        return ["bool", value]
    if isinstance(value, int):
        return ["integer", value]
    return ["string", value]

VM_DRIVER = """
import io
import json
import sys
import tomllib

""" + inspect.getsource(fingerprint) + """
def result(path):
    with io.BufferedReader(io.FileIO(path, "r")) as stream:
        try:
            parsed = tomllib.load(stream)
        except UnicodeDecodeError:
            return ["utf8"]
        except RecursionError:
            return ["limit"]
        except tomllib.TOMLDecodeError as error:
            if error.msg == "Date and time literals are not supported":
                return ["date"]
            return ["syntax", error.pos, error.lineno, error.colno]
    return ["ok", fingerprint(parsed)]

for path in sys.argv[1:]:
    print(json.dumps(result(path)))
"""


def contains_date(value):
    if isinstance(value, dict):
        return any(contains_date(item) for item in value.values())
    if isinstance(value, list):
        return any(contains_date(item) for item in value)
    return isinstance(value, (datetime.date, datetime.time))


def cpython_expected(path):
    try:
        parsed = tomllib.loads(path.read_bytes().decode("utf-8"))
    except UnicodeDecodeError:
        return ["utf8"]
    except tomllib.TOMLDecodeError as error:
        return ["syntax", error.pos, error.lineno, error.colno]
    if contains_date(parsed):
        return ["date"]
    return ["ok", fingerprint(parsed)]


def tagged_fingerprint(value):
    if isinstance(value, list):
        return [tagged_fingerprint(item) for item in value]
    kind = value.get("type")
    if isinstance(kind, str) and isinstance(value.get("value"), str):
        token = value["value"]
        if kind in DATE_TYPES:
            return ["date"]
        if kind == "float":
            return [kind, float(token).hex()]
        if kind == "integer":
            return [kind, int(token)]
        if kind == "bool":
            return [kind, token == "true"]
        if kind == "string":
            return [kind, token]
        raise ValueError(f"Unknown toml-test value type {kind!r}")
    return {name: tagged_fingerprint(item) for name, item in value.items()}


def has_date_tag(value):
    if isinstance(value, dict):
        return any(has_date_tag(item) for item in value.values())
    if isinstance(value, list):
        return value == ["date"] or any(has_date_tag(item) for item in value)
    return False


def toml_test_expected(path):
    if path.with_suffix(".json").is_file():
        tagged = json.loads(path.with_suffix(".json").read_text(encoding="utf-8"))
        value = tagged_fingerprint(tagged)
        return ["date"] if has_date_tag(value) else ["ok", value]
    try:
        path.read_bytes().decode("utf-8")
    except UnicodeDecodeError:
        return ["utf8"]
    return ["syntax"]


def run_corpus(vm, driver, name, root, cases, expected):
    counts = Counter()
    failures = []
    for start in range(0, len(cases), 64):
        batch = cases[start:start + 64]
        output = subprocess.run(
            [vm, driver, *batch], cwd=ROOT, check=True, capture_output=True,
            encoding="utf-8", timeout=60,
        )
        results = [json.loads(line) for line in output.stdout.splitlines()]
        for path, actual in zip(batch, results, strict=True):
            wanted = expected(path)
            # Range-invalid dates are also rejected at the unsupported literal.
            if path.relative_to(root).parts[0] == "invalid" and actual == ["date"]:
                if wanted[0] == "syntax" and cpython_expected(path)[0] == "syntax":
                    counts["invalid date rejected"] += 1
                    continue
            if actual != wanted and not (wanted == ["syntax"] and actual[0] == "syntax"):
                failures.append(f"{path.relative_to(root)} expected {wanted!r}, got {actual!r}")
                continue
            counts[actual[0]] += 1
            if actual == ["date"]:
                print(f"{name} deferred date/time  {path.relative_to(root)}")
    print(f"{name}  {sum(counts.values())}/{len(cases)} matched  {dict(counts)}")
    return failures


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("toml_test", type=Path, help="root of the toml-test v2.2.0 checkout")
    parser.add_argument("--vm", type=Path, default=ROOT / "build-debug/src/clovervm")
    parser.add_argument(
        "--cpython-data", type=Path,
        default=Path(tomllib.__file__).parents[1] / "test/test_tomllib/data",
    )
    args = parser.parse_args()
    if sys.version_info[:3] != (3, 14, 10):
        parser.error("run with CPython 3.14.10")
    cpython_data = args.cpython_data.resolve()
    cpython_cases = sorted(cpython_data.rglob("*.toml"))
    if not cpython_cases:
        parser.error("could not find CPython test_tomllib fixtures")
    tests = args.toml_test.resolve() / "tests"
    manifest = (tests / "files-toml-1.0.0").read_text(encoding="utf-8")
    toml_cases = [tests / name for name in manifest.splitlines() if name.endswith(".toml")]
    with tempfile.TemporaryDirectory() as temp:
        driver = Path(temp) / "driver.py"
        driver.write_text(VM_DRIVER, encoding="utf-8")
        failures = run_corpus(
            args.vm.resolve(), driver, "CPython 3.14.10",
            cpython_data, cpython_cases, cpython_expected,
        )
        failures += run_corpus(
            args.vm.resolve(), driver, "toml-test 2.2.0 TOML 1.0",
            tests, toml_cases, toml_test_expected,
        )
    if failures:
        raise SystemExit("\n".join(failures))


if __name__ == "__main__":
    main()
