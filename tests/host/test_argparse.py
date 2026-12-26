"""Compare the supported argparse slice with CPython 3.14.10.

Run: python3.14 tests/host/test_argparse.py build-debug/src/clovervm
"""
import itertools
import os
from pathlib import Path
import subprocess
import sys
import tempfile


DRIVER = """
import argparse

def run(positional_count, tail, cases):
    parser = argparse.ArgumentParser("tool", add_help=False, exit_on_error=False)
    parser.suggest_on_error = False
    parser.add_argument("-v", "--verbose", action="store_true")
    parser.add_argument("-q", action="store_false")
    parser.add_argument("-n", "--number", type=int)
    parser.add_argument("--number-format", nargs="?", const="hex", choices=["dec", "hex"])
    for index in range(positional_count):
        parser.add_argument("p" + str(index))
    if tail is not None:
        parser.add_argument("tail", nargs=tail)
    for args in cases:
        for known in (False, True):
            namespace = argparse.Namespace(existing=True)
            message = None
            extras = None
            try:
                if known:
                    result = parser.parse_known_args(args, namespace)
                    assert result[0] is namespace
                    extras = result[1]
                else:
                    assert parser.parse_args(args, namespace) is namespace
            except argparse.ArgumentError as error:
                message = str(error)
            print(str(message) + " | " + repr(namespace) + " | " + repr(extras))
"""


def run(command, path):
    return subprocess.run(
        [command, str(path)], check=True, capture_output=True, text=True,
        env=dict(os.environ, COLUMNS="80", PYTHON_COLORS="0"),
    ).stdout.splitlines()


def main():
    vm = str(Path(sys.argv[1]).resolve())
    shared = Path(__file__).resolve().parents[1] / "python"
    for fixture in ("test_argparse.py", "test_argparse_callbacks.py", "test_argparse_cli.py"):
        run(sys.executable, shared / fixture)
        run(vm, shared / fixture)

    tokens = ("a", "-", "--", "-2", "-v", "-n", "-vq", "-vn",
              "-vn=2", "--numb", "--number-format", "--number=2", "--bad")
    cases = list(itertools.chain.from_iterable(
        itertools.product(tokens, repeat=count) for count in range(3)
    ))
    cases.extend([
        ("a", "-v", "b", "--", "-n"),
        ("a", "b", "-v", "c"),
        ("-v", "--", "--", "--"),
        ("a", "-n", "--", "b"),
        ("--number-format", "hex", "a", "-v"),
        ("--number-format", "oct", "--bad"),
        ("a", "b", "--", "-q", "-n"),
        ("-n", "-2x", "a"),
        ("-v-q", "a"),
    ])
    checked = 0
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "probe.py"
        for count, tail in itertools.product(range(3), (None, "?", "*", "+")):
            for start in range(0, len(cases), 80):
                batch = cases[start:start + 80]
                path.write_text(DRIVER + f"\nrun({count}, {tail!r}, {batch!r})\n")
                expected = run(sys.executable, path)
                actual = run(vm, path)
                parsed_cases = list(itertools.product(batch, ("parse_args", "parse_known_args")))
                if len(expected) != len(parsed_cases) or len(actual) != len(parsed_cases):
                    raise AssertionError((count, tail, len(expected), len(actual)))
                for (argv, method), reference, result in zip(parsed_cases, expected, actual):
                    if reference != result:
                        raise AssertionError(
                            f"{method}: positionals={count}, tail={tail!r}, argv={argv!r}\n"
                            f"CPython {reference}\nCloverVM {result}"
                        )
                checked += len(parsed_cases)
    print(f"CPython and CloverVM matched on {checked} parser calls")


if __name__ == "__main__":
    main()
