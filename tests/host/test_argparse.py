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
    probe(parser, cases)


def run_subparsers(positional_count, cases):
    parser = argparse.ArgumentParser("tool", add_help=False, exit_on_error=False)
    parser.suggest_on_error = False
    parser.add_argument("-v", action="store_true")
    parser.add_argument("--mode", default="parent")
    for index in range(positional_count):
        parser.add_argument("p" + str(index))
    sub = parser.add_subparsers(dest="command", required=True)
    child = sub.add_parser("run", aliases=["r"], add_help=False, exit_on_error=False)
    child.add_argument("payload", nargs="?")
    child.add_argument("--mode", default="child")
    child.add_argument("-n", type=int)
    sub.add_parser("other", add_help=False, exit_on_error=False)
    probe(parser, cases)


def probe(parser, cases):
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


def run_output(command, path, columns="80"):
    env = dict(os.environ, PYTHON_COLORS="0")
    if columns is None:
        env.pop("COLUMNS", None)
    else:
        env["COLUMNS"] = columns
    return subprocess.run(
        [command, str(path)], check=True, capture_output=True, text=True,
        env=env,
    ).stdout


def run(command, path):
    return run_output(command, path).splitlines()


def compare_help_widths(vm, path):
    path.write_text(r"""
import argparse
import os
import sys

parser = argparse.ArgumentParser(
    "wire", add_help=False,
    description="\tRead one well-tested record.\n\nThen write the result out.",
    epilog="More examples for %(prog)s: 123456789012345678901234567890.")
sys.stdout.write(parser.format_help())
grouped = argparse.ArgumentParser("wire", add_help=False)
grouped.add_argument_group(
    "Details", "For %(prog)s, describe the next well-tested record.")
sys.stdout.write(grouped.format_help())
if hasattr(os, "environ"):
    os.environ["COLUMNS"] = "18"
else:
    os.putenv("COLUMNS", "18")
sys.stdout.write(parser.format_help())
sys.stdout.write(grouped.format_help())
""")
    widths = (None, "", "bad", b"\xff", "0", "-3", "1", "18", "38", "80")
    for columns in widths:
        expected = run_output(sys.executable, path, columns)
        actual = run_output(vm, path, columns)
        if expected != actual:
            raise AssertionError(
                f"COLUMNS={columns!r}:\nCPython {expected!r}\nCloverVM {actual!r}"
            )
    return len(widths)


def compare(vm, path, driver_call, cases):
    path.write_text(DRIVER + f"\n{driver_call}\n")
    expected = run(sys.executable, path)
    actual = run(vm, path)
    parsed_cases = list(itertools.product(cases, ("parse_args", "parse_known_args")))
    if len(expected) != len(parsed_cases) or len(actual) != len(parsed_cases):
        raise AssertionError((driver_call, len(expected), len(actual)))
    for (argv, method), reference, result in zip(parsed_cases, expected, actual):
        if reference != result:
            raise AssertionError(
                f"{method}: argv={argv!r}\n"
                f"CPython {reference}\nCloverVM {result}\n"
                f"Probe {driver_call.partition('[')[0]}"
            )
    return len(parsed_cases)


def main():
    vm = str(Path(sys.argv[1]).resolve())
    shared = Path(__file__).resolve().parents[1] / "python"
    for fixture in ("test_argparse.py", "test_argparse_callbacks.py", "test_argparse_cli.py",
                    "test_argparse_subparsers.py"):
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
        width_cases = compare_help_widths(vm, path)
        for count, tail in itertools.product(range(3), (None, "?", "*", "+")):
            for start in range(0, len(cases), 80):
                batch = cases[start:start + 80]
                checked += compare(vm, path, f"run({count}, {tail!r}, {batch!r})", batch)

        for count in range(3):
            prefixes = [("project",) * count, ("--",) + ("project",) * count]
            prefixes.extend(("-vx", "--unknown", "--mode=explicit") + prefix
                            for prefix in prefixes[:])
            cases = [
                prefix + command + suffix
                for prefix, command, suffix in itertools.product(
                    prefixes, ((), ("run",), ("r",), ("other",), ("unknown",)),
                    ((), ("--", "-v"), ("--", "--"), ("-v", "--unknown", "payload"),
                     ("--mode", "chosen", "payload"), ("-n", "invalid"),
                     ("-n", "2", "--unknown", "payload"), ("--mode",)))
            ]
            for start in range(0, len(cases), 80):
                batch = cases[start:start + 80]
                checked += compare(vm, path, f"run_subparsers({count}, {batch!r})", batch)
    print(f"CPython and CloverVM matched on {checked} parser calls and {width_cases} help widths")


if __name__ == "__main__":
    main()
