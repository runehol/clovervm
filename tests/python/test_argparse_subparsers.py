import argparse
import sys
from io import StringIO


def expect_argument_error(parser, args, message, *, known=True):
    try:
        if known:
            parser.parse_known_args(args)
        else:
            parser.parse_args(args)
    except argparse.ArgumentError as error:
        assert str(error) == message, str(error)
    else:
        raise AssertionError("expected ArgumentError")


def expect_exit(parser, args, status, owner, message=None, *, known=True):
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
            assert error.code == status
        else:
            raise AssertionError("expected SystemExit")
        if status == 0:
            assert out.getvalue() == owner.format_help()
            assert err.getvalue() == ""
        else:
            assert out.getvalue() == ""
            assert err.getvalue() == (
                owner.format_usage() + owner.prog + ": error: " + message + "\n")
    finally:
        sys.stdout = saved_stdout
        sys.stderr = saved_stderr


parser = argparse.ArgumentParser("wire", exit_on_error=False,
                                 description="Wire tools.", epilog="Choose one.")
parser.suggest_on_error = False
parser.add_argument("--mode", default="parent")
parser.add_argument("-v", action="store_true")
commands = parser.add_subparsers(dest="command", required=True, help="wire operations")
encode = commands.add_parser("encode", aliases=["e"], help="encode JSON",
                             description="%(prog)s",
                             epilog="One record.",
                             exit_on_error=False)
encode.add_argument("json", nargs="?")
encode.add_argument("--mode", default="child")
encode.add_argument("--count", type=int)
commands.add_parser("codes", help="show codes")

supplied = argparse.Namespace(seed=1, mode="supplied")
argv = ["--outer", "-vx", "--mode", "explicit", "e", "--inner", "{}"]
result = parser.parse_known_args(argv, supplied)
assert result[0] is supplied
assert supplied == argparse.Namespace(
    seed=1, mode="child", v=True, command="e", json="{}", count=None)
assert result[1] == ["--outer", "-x", "--inner"]
assert argv == ["--outer", "-vx", "--mode", "explicit", "e", "--inner", "{}"]
assert parser.parse_args(["codes"]) == argparse.Namespace(
    mode="parent", v=False, command="codes")
assert parser.parse_known_args(["encode", "-v"])[1] == ["-v"]
assert parser.parse_args(["--", "e", "--mode", "chosen"]).mode == "chosen"
assert parser.parse_known_args(["e", "--", "--mode", "payload"]) == (
    argparse.Namespace(mode="child", v=False, command="e", json="--mode", count=None),
    ["payload"])
expect_argument_error(parser, ["--mode", "encode"],
                      "the following arguments are required: command")
expect_argument_error(parser, ["enc"],
                      "argument command: invalid choice: 'enc' (choose from 'encode', 'e', 'codes')")
expect_argument_error(parser, ["e", "--count", "bad"],
                      "argument --count: invalid int value: 'bad'")
expect_argument_error(parser, ["--outer", "e", "--inner"],
                      "unrecognized arguments: --outer --inner", known=False)

assert parser.format_usage() == "usage: wire [-h] [--mode MODE] [-v] {encode,e,codes} ...\n"
help_text = parser.format_help()
assert "wire operations" in help_text
assert "encode (e)" in help_text and "encode JSON" in help_text
assert "codes" in help_text and "show codes" in help_text
assert encode.prog == "wire encode"
expect_exit(parser, ["--help", "e"], 0, parser)
expect_exit(parser, ["e", "--help"], 0, encode)
expect_exit(parser, ["encode", "--help"], 0, encode)
expect_exit(parser, ["--help"], 0, parser)
parent_help = parser.format_help()
assert parent_help.startswith(parser.format_usage() + "\nWire tools.\n\n")
assert parent_help.endswith("\n\nChoose one.\n")
assert "encode JSON" in parent_help
assert "\n\nwire encode\n\n" not in parent_help
assert "One record." not in parent_help
child_help = encode.format_help()
assert child_help.startswith(encode.format_usage() + "\nwire encode\n\n")
assert child_help.endswith("\n\nOne record.\n")
assert "Wire tools." not in child_help
assert "Choose one." not in child_help

try:
    parser.add_subparsers()
except ValueError as error:
    assert str(error) == "cannot have multiple subparser arguments"
else:
    raise AssertionError("expected a second subparser action to fail")
for name in ("encode", "e"):
    try:
        commands.add_parser(name)
    except ValueError as error:
        assert str(error) == "conflicting subparser: " + name
    else:
        raise AssertionError("expected a command name conflict")
try:
    commands.add_parser("decode", aliases=["d", "e"])
except ValueError as error:
    assert str(error) == "conflicting subparser alias: e"
else:
    raise AssertionError("expected a command alias conflict")
decode = commands.add_parser(name="decode", aliases=("d",), prog="wire-d")
assert decode.prog == "wire-d"
assert parser.parse_args(["d"]).command == "d"

empty = argparse.ArgumentParser("empty", exit_on_error=False)
empty.add_subparsers()
assert empty.parse_known_args([]) == (argparse.Namespace(), [])
expect_argument_error(empty, ["any"], "invalid choice: 'any' (choose from )")

outer = argparse.ArgumentParser("outer", exit_on_error=False)
outer.add_argument("project")
outer.add_argument("--quiet", action="store_true")
sub = outer.add_subparsers(metavar="COMMAND")
middle = sub.add_parser("open", aliases=["o"], exit_on_error=False)
assert middle.prog == "outer project open"
assert outer.parse_args(["sample"]) == argparse.Namespace(project="sample", quiet=False)
sub.required = True
expect_argument_error(outer, ["sample"], "the following arguments are required: COMMAND")
inner = middle.add_subparsers(dest="action", prog="custom")
show = inner.add_parser("show", aliases=["s"], exit_on_error=False)
show.add_argument("--name")
assert show.prog == "custom show"
assert middle.parse_args([]) == argparse.Namespace(action=None)
result = outer.parse_known_args(
    ["sample", "--quiet", "--", "o", "--one", "s", "--name", "thing", "--two"])
assert result == (
    argparse.Namespace(project="sample", quiet=True, action="s", name="thing"),
    ["--one", "--two"])
expect_exit(outer, ["sample", "o", "s", "--help"], 0, show)

for parent_exits in (False, True):
    for child_exits in (False, True):
        root = argparse.ArgumentParser("root", exit_on_error=parent_exits)
        action = root.add_subparsers(required=True)
        run = action.add_parser("run", exit_on_error=child_exits)
        run.add_argument("--number", type=int, required=True)
        args = ["run", "--number", "bad"]
        message = "argument --number: invalid int value: 'bad'"
        if child_exits:
            expect_exit(root, args, 2, run, message)
        elif parent_exits:
            expect_exit(root, args, 2, root, message)
        else:
            expect_argument_error(root, args, message)
        if parent_exits:
            expect_exit(root, [], 2, root, "the following arguments are required: {run}")
            expect_exit(root, ["run", "--number", "1", "--extra"], 2, root,
                        "unrecognized arguments: --extra", known=False)


class CustomParser(argparse.ArgumentParser):
    def error(self, message):
        raise RuntimeError(self.prog + ": " + message)


root = CustomParser("custom")
run = root.add_subparsers().add_parser("run")
assert run.__class__ is CustomParser
run.add_argument("payload")
try:
    root.parse_known_args(["run"])
except RuntimeError as error:
    assert str(error) == "custom run: the following arguments are required: payload"
else:
    raise AssertionError("expected the child's error override")


parser = argparse.ArgumentParser("tool", exit_on_error=False)
commands = parser.add_subparsers(dest="command")
commands.add_parser("run")


class RemovingNamespace(argparse.Namespace):
    def get_command(self):
        return self._command

    def set_command(self, value):
        if value == "run":
            del commands.choices["run"]
        self._command = value

    command = property(get_command, set_command)


try:
    parser.parse_known_args(["run"], RemovingNamespace())
except argparse.ArgumentError as error:
    assert str(error) == "argument command: unknown parser 'run' (choices: )"
else:
    raise AssertionError("expected ArgumentError after the command was removed")
