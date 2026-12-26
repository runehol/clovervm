import argparse
import sys
from io import StringIO


def expect_exit(parser, args, code, stdout="", stderr="", *, known=False):
    saved_stdout = sys.stdout
    saved_stderr = sys.stderr
    out = StringIO()
    err = StringIO()
    sys.stdout = out
    sys.stderr = err
    try:
        try:
            if known:
                parser.parse_known_args(args)
            else:
                parser.parse_args(args)
        except SystemExit as error:
            assert error.code == code
        else:
            raise AssertionError("expected SystemExit")
        assert out.getvalue() == stdout, out.getvalue()
        assert err.getvalue() == stderr, err.getvalue()
    finally:
        sys.stdout = saved_stdout
        sys.stderr = saved_stderr


saved_argv = sys.argv
try:
    sys.argv = ["/example/nested/tool.py", "first"]
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("item", nargs="?")
    assert parser.prog == "tool.py"
    assert parser.parse_args().item == "first"
    sys.argv = ["new.py", "second"]
    assert parser.prog == "tool.py"
    assert parser.parse_args(args=None).item == "second"
    assert parser.parse_args([]).item is None
    assert parser.parse_args(["explicit"]).item == "explicit"
    assert sys.argv == ["new.py", "second"]
    assert argparse.ArgumentParser(prog="").prog == ""
    assert argparse.ArgumentParser(prog="nested/explicit").prog == "nested/explicit"
finally:
    sys.argv = saved_argv


parser = argparse.ArgumentParser("tool", exit_on_error=False)
parser.add_argument("-v", action="store_true")
parser.add_argument("--count", type=int)
parser.add_argument("--color", action="store_true")
parser.add_argument("item", help="item to process")
assert parser.parse_args(["item"]) == argparse.Namespace(
    v=False, count=None, color=False, item="item")
help_text = parser.format_help()
usage = help_text.partition("\n\n")[0]
assert usage.split() == "usage: tool [-h] [-v] [--count COUNT] [--color] item".split()
assert "item to process" in help_text
assert "-h, --help" in help_text
for args in (["-h"], ["--help"], ["--he"], ["-vh"], ["--unknown", "--help"]):
    expect_exit(parser, args, 0, stdout=help_text)
assert parser.parse_args(["--", "--help"]).item == "--help"
expect_exit(parser, ["--unknown", "--help"], 0, stdout=help_text, known=True)

saved_stdout = sys.stdout
saved_stderr = sys.stderr
sys.stdout = StringIO()
sys.stderr = StringIO()
try:
    for case in (
        ([], "the following arguments are required: item"),
        (["item", "--bad"], "unrecognized arguments: --bad"),
        (["--count", "bad", "--help"], "argument --count: invalid int value: 'bad'"),
        (["--count"], "argument --count: expected one argument"),
        (["--co"], "ambiguous option: --co could match --count, --color"),
        (["--help=bad"], "argument -h/--help: ignored explicit argument 'bad'"),
    ):
        try:
            parser.parse_args(case[0])
        except argparse.ArgumentError as error:
            assert str(error) == case[1]
        else:
            raise AssertionError("expected ArgumentError")
    try:
        parser.add_argument("-h")
    except argparse.ArgumentError as error:
        assert str(error) == "argument -h: conflicting option string: -h"
    else:
        raise AssertionError("expected a help option conflict")
    assert sys.stdout.getvalue() == sys.stderr.getvalue() == ""
finally:
    sys.stdout = saved_stdout
    sys.stderr = saved_stderr

parser = argparse.ArgumentParser("tool", add_help=False)
expect_exit(parser, ["-h"], 2,
            stderr="usage: tool\ntool: error: unrecognized arguments: -h\n")
assert parser.parse_known_args(["-h"]) == (argparse.Namespace(), ["-h"])
parser.add_argument("--count", type=int)
expect_exit(parser, ["--extra", "--count", "bad"], 2, known=True,
            stderr="usage: tool [--count COUNT]\ntool: error: argument --count: invalid int value: 'bad'\n")
parser.add_argument("-h", "--help", action="store_true")
assert parser.parse_args(["--help"]).help


def test_parse_known_cli():
    parser = argparse.ArgumentParser("tool", add_help=False)
    saved_argv = sys.argv
    try:
        sys.argv = ["tool", "--unknown"]
        assert parser.parse_known_args() == (argparse.Namespace(), ["--unknown"])
        assert sys.argv == ["tool", "--unknown"]
    finally:
        sys.argv = saved_argv

    class ReturningErrorParser(argparse.ArgumentParser):
        def error(self, message):
            self.errors.append(message)

    parser = ReturningErrorParser("tool", add_help=False)
    parser.errors = []
    parser.add_argument("-v", action="store_true")
    parser.add_argument("--count")
    args = ["-v", "--extra", "--count"]
    result = parser.parse_known_args(args)
    assert result[0].v and result[0].count is None
    assert result[1] == args and result[1] is not args
    assert parser.errors == ["argument --count: expected one argument"]


test_parse_known_cli()


parser = argparse.ArgumentParser("tool", add_help=False, exit_on_error=False)
action = parser.add_argument("--value", metavar="VALUE")


def invalidate_dest(value):
    action.dest = None
    return value


parser.add_argument("--mutate", type=invalidate_dest)
try:
    parser.parse_args(["--mutate", "yes", "--value", "text"])
except TypeError:
    pass
else:
    raise AssertionError("expected an invalid destination error")


parser = argparse.ArgumentParser("tool", add_help=False)


def flip_exit_on_error(value):
    parser.exit_on_error = not parser.exit_on_error
    return value


parser.add_argument("--value", type=flip_exit_on_error)
args = ["--value", "text", "--extra"]
try:
    parser.parse_args(args)
except argparse.ArgumentError as error:
    assert str(error) == "unrecognized arguments: --extra"
else:
    raise AssertionError("expected ArgumentError")
expect_exit(parser, args, 2,
            stderr="usage: tool [--value VALUE]\ntool: error: unrecognized arguments: --extra\n")


parser = argparse.ArgumentParser("tool")
parser.add_argument("--wide", metavar="".ljust(256, "W"), help="wide argument")
help_parts = parser.format_help().partition("  -h, --help")
assert help_parts[1]
assert len(help_parts[2].partition("\n")[0]) < 80


class BrokenStream:
    def write(self, message):
        raise OSError("write failed")


parser = argparse.ArgumentParser("tool")
saved_stdout = sys.stdout
saved_stderr = sys.stderr
try:
    # Argparse uses stderr when stdout is None, and ignores stream write errors.
    sys.stdout = None
    sys.stderr = StringIO()
    parser.print_help()
    assert sys.stderr.getvalue() == parser.format_help()

    sys.stdout = object()
    sys.stderr = BrokenStream()
    for case in ((["-h"], 0), (["--bad"], 2)):
        try:
            parser.parse_args(case[0])
        except SystemExit as error:
            assert error.code == case[1]
        else:
            raise AssertionError("expected SystemExit")
finally:
    sys.stdout = saved_stdout
    sys.stderr = saved_stderr
