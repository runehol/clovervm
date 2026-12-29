import argparse


def parser(**kwargs):
    result = argparse.ArgumentParser(
        "tool", add_help=False, exit_on_error=False, **kwargs)
    result.suggest_on_error = False
    return result


def error_message(p, args, namespace=None):
    try:
        p.parse_args(args, namespace)
    except argparse.ArgumentError as error:
        return str(error)
    raise AssertionError("expected ArgumentError")


p = parser()
p.add_argument("source", metavar="FILE")
p.add_argument("rest", nargs="*")
verbose = p.add_argument("-v", "--verbose", action="store_true")
p.add_argument("-q", "--quiet", action="store_false")
p.add_argument("-n", "--number", type=int)
p.add_argument("--number-format", dest="format")
assert verbose.dest == "verbose"
assert verbose.option_strings == ["-v", "--verbose"]
assert verbose.nargs == 0 and verbose.const is True and verbose.default is False

argv = ["-vq", "-n-2", "file", "-"]
actual = p.parse_args(argv)
assert argv == ["-vq", "-n-2", "file", "-"]
assert actual == argparse.Namespace(
    rest=["-"], source="file", quiet=False, format=None, number=-2, verbose=True)
assert actual != argparse.Namespace(source="file")
assert "source" in actual and "missing" not in actual
assert actual.number == -2
assert p.parse_args(("--number=3", "file", "--", "-v", "--")).rest == ["-v", "--"]
assert p.parse_args(["-"]).source == "-"
assert p.parse_args([""]).source == ""
assert p.parse_args(["-2junk"]).source == "-2junk"
assert p.parse_args(["-.2"]).source == "-.2"
assert p.parse_args(["-a b"]).source == "-a b"
assert error_message(p, ["--numb=3", "file"]) == (
    "ambiguous option: --numb=3 could match --number, --number-format")
assert error_message(p, ["file", "a", "-v", "b"]) == "unrecognized arguments: b"
assert error_message(p, ["-n", "--", "file"]) == (
    "argument -n/--number: expected one argument")
assert error_message(p, ["--unknown"]) == "the following arguments are required: FILE"
assert error_message(p, ["--unknown", "file"]) == "unrecognized arguments: --unknown"
assert error_message(p, ["-v=1", "file"]) == (
    "argument -v/--verbose: ignored explicit argument '1'")
namespace = argparse.Namespace()
assert error_message(p, ["file", "-vx"], namespace) == "unrecognized arguments: -x"
assert namespace.verbose is True
namespace = argparse.Namespace()
assert error_message(p, ["file", "-v-q"], namespace) == (
    "argument -v/--verbose: ignored explicit argument '-q'")
assert namespace.verbose is False
namespace = argparse.Namespace()
assert error_message(p, ["file", "-vn"], namespace) == (
    "argument -n/--number: expected one argument")
assert namespace.verbose is False

fixed = parser(allow_abbrev=False)
fixed.add_argument("-v", action="store_true")
fixed.add_argument("-q", action="store_true", default="fallback")
fixed.add_argument("--verbose")
assert fixed.parse_args(["-vq"]).q is True
assert fixed.parse_args(["-v"]).q == "fallback"
assert error_message(fixed, ["--verb", "x"]) == "unrecognized arguments: --verb x"
assert error_message(fixed, ["--"]) == "unrecognized arguments: --"

numeric = parser()
numeric.add_argument("-1", action="store_true")
numeric.add_argument("number")
assert error_message(numeric, ["-2"]) == "the following arguments are required: number"
assert numeric.parse_args(["--", "-2"]).number == "-2"
assert getattr(numeric.parse_args(["-1", "5"]), "1") is True

optional = parser()
optional.add_argument("--mode", nargs="?", const="3", default="4", type=int, choices=[1, 2])
optional.add_argument("name", nargs="?", default="5", type=int, choices=(1, 2))
assert optional.parse_args([]) == argparse.Namespace(mode=4, name=5)
assert optional.parse_args(["--mode"]) == argparse.Namespace(mode=3, name=5)
assert optional.parse_args(["--mode", "1", "2"]) == argparse.Namespace(mode=1, name=2)
existing = argparse.Namespace(mode=2, name=1)
assert optional.parse_args([], existing) is existing
assert existing.mode == 2 and existing.name == 5
assert error_message(optional, ["--mode="]) == "argument --mode: invalid int value: ''"
assert error_message(optional, ["--mode", "5"]) == (
    "argument --mode: invalid choice: '5' (choose from '1', '2')")
assert optional.format_usage() == "usage: tool [--mode [{1,2}]] [{1,2}]\n"
assert repr(argparse.Namespace(b=2, a=1)) == "Namespace(b=2, a=1)"
assert repr(argparse.Namespace(**{"not-an-id": 1, "a": 2})) == (
    "Namespace(a=2, **{'not-an-id': 1})")

letters = parser()
letters.add_argument("--letter", choices="ab", required=True)
assert letters.parse_args(["--letter", "a"]).letter == "a"
assert error_message(letters, ["--letter", "ab"]) == (
    "argument --letter: invalid choice: 'ab' (choose from 'a', 'b')")
assert error_message(letters, []) == "the following arguments are required: --letter"

events = []
order = parser()


def convert(token):
    events.append(token)
    if token == "again":
        assert order.parse_args(["--needed", "inner", "inside"]).filename == "inside"
        return 1
    if token == "custom":
        raise argparse.ArgumentTypeError("converter detail")
    if token == "explode":
        raise RuntimeError("escaped")
    return int(token)


order.add_argument("--fallback", type=convert, default="6", choices=[1])
order.add_argument("--needed", required=True)
order.add_argument("--n", type=convert, choices=[1, 2])
order.add_argument("filename", metavar="FILE")
n = argparse.Namespace(extra=True, n=2)
assert error_message(order, ["--bogus"], n) == (
    "the following arguments are required: --needed, FILE")
assert events == ["6"] and n.fallback == 6 and n.n == 2
events.clear()
result = order.parse_args(["--needed", "Y", "file", "--n", "again", "--n", "2"], n)
assert result is n and n.extra is True and n.n == 2 and n.filename == "file"
assert events == ["again", "6", "2"]
assert error_message(order, ["--bogus", "--n", "custom"]) == (
    "argument --n: converter detail")
try:
    optional.parse_args(["--mode="])
except argparse.ArgumentError as error:
    assert isinstance(error.__context__, ValueError)
else:
    raise AssertionError("expected a chained conversion error")
try:
    order.parse_args(["--n", "explode"])
except RuntimeError as error:
    assert str(error) == "escaped"
else:
    raise AssertionError("expected converter exception")

many = parser()
many.add_argument("numbers", nargs="+", type=convert, choices=[1, 2])
events.clear()
assert error_message(many, ["3", "2"]) == (
    "argument numbers: invalid choice: '3' (choose from '1', '2')")
assert events == ["3", "2"]
assert error_message(many, ["--"]) == "the following arguments are required: numbers"
assert many.parse_args(["1", "2"]).numbers == [1, 2]
assert many.format_usage() == "usage: tool {1,2} [{1,2} ...]\n"

registration = parser()
registration.add_argument("--taken")
try:
    registration.add_argument("--taken", "--fresh", type=5)
except TypeError as error:
    assert str(error) == "5 is not callable"
else:
    raise AssertionError("expected converter validation before conflict checking")
try:
    registration.add_argument("--taken", "--fresh")
except argparse.ArgumentError as error:
    assert str(error) == "argument --taken/--fresh: conflicting option string: --taken"
else:
    raise AssertionError("expected conflicting alias")
assert error_message(registration, ["--fresh", "x"]) == "unrecognized arguments: --fresh x"
registration.add_argument("--fresh", metavar="VALUE")
assert registration.parse_args(["--fresh", "x"]).fresh == "x"
assert registration.format_usage() == "usage: tool [--taken TAKEN] [--fresh VALUE]\n"

cluster = "-"
for i in range(48):
    cluster += "v"
assert p.parse_args([cluster + "n=25", "file"]).number == 25


def test_parse_known_args():
    known = parser()
    known.add_argument("-v", action="store_true")
    known.add_argument("--count", type=int, default="4")
    argv = ["before", "--unknown=value", "-vZ", "--", "--count", "--"]
    original = argv[:]
    supplied = argparse.Namespace(existing=True)
    result = known.parse_known_args(args=iter(argv), namespace=supplied)
    assert result[0] is supplied
    assert supplied == argparse.Namespace(existing=True, v=True, count=4)
    assert result[1] == ["before", "--unknown=value", "-Z", "--", "--count", "--"]
    assert argv == original
    assert error_message(known, argv) == "unrecognized arguments: " + " ".join(result[1])

    supplied.count = 9
    result = known.parse_known_args((), supplied)
    assert result[0] is supplied and supplied.count == 9 and result[1] == []
    result[1].append("changed")
    assert known.parse_known_args(())[1] == []

    known.add_argument("item", nargs="?")
    result = known.parse_known_args(["--", "--count", "--", "last"])
    assert result[0].item == "--count"
    assert result[1] == ["--", "last"]

    known.add_argument("--mode", required=True, choices=["fast"])
    for case in (
        (["--unknown"], "the following arguments are required: --mode"),
        (["--unknown", "--mode"], "argument --mode: expected one argument"),
        (["--unknown", "--count", "bad"], "argument --count: invalid int value: 'bad'"),
        (["--unknown", "--mode", "bad"],
         "argument --mode: invalid choice: 'bad' (choose from 'fast')"),
    ):
        try:
            known.parse_known_args(case[0])
        except argparse.ArgumentError as error:
            assert str(error) == case[1]
        else:
            raise AssertionError("expected ArgumentError")

    class ParserWithPrivateHelper(argparse.ArgumentParser):
        def _parse(self, text):
            return text.strip()

    subclass = ParserWithPrivateHelper("tool", add_help=False)
    subclass.add_argument("item")
    assert subclass.parse_args(["file"]).item == "file"
    result = subclass.parse_known_args(["file", "--unknown"])
    assert result[0].item == "file" and result[1] == ["--unknown"]


test_parse_known_args()


def test_mutually_exclusive_groups():
    parser = argparse.ArgumentParser("tool", add_help=False, exit_on_error=False)
    parser.add_mutually_exclusive_group()
    group = parser.add_mutually_exclusive_group(required=True)
    flag = group.add_argument("-a", "--alpha", action="store_true", default=True)
    parser.add_argument("-v", action="store_true")
    group.add_argument("-b", "--beta", nargs="?", metavar="VAL")
    other = parser.add_mutually_exclusive_group()
    other.add_argument("-x", action="store_true")
    other.add_argument("-y", action="store_true")
    assert flag.dest == "alpha"
    usage = "usage: tool (-a | -b [VAL]) [-v] [-x | -y]\n"
    assert parser.format_usage() == usage
    help_text = parser.format_help()
    assert help_text.startswith(usage)
    assert help_text.find("-a, --alpha") < help_text.find("  -v") < help_text.find("-b, --beta")
    assert parser.parse_args(["--alph", "-a", "-x"]).alpha
    assert parser.parse_args(["-b"]).beta is None
    result = parser.parse_known_args(["--beta=hello", "--unknown"])
    assert result[0].beta == "hello" and result[1] == ["--unknown"]
    assert error_message(parser, ["-ab"]) == (
        "argument -b/--beta: not allowed with argument -a/--alpha")
    assert error_message(parser, ["-x", "-y"]) == "argument -y: not allowed with argument -x"
    assert error_message(parser, ["--unknown"]) == (
        "one of the arguments -a/--alpha -b/--beta is required")
    parser.add_argument("--must", required=True)
    assert error_message(parser, []) == "the following arguments are required: --must"

    singleton = argparse.ArgumentParser("tool", add_help=False, exit_on_error=False)
    only = singleton.add_mutually_exclusive_group(required=True)
    assert singleton.format_usage() == "usage: tool\n"
    assert error_message(singleton, []) == "one of the arguments  is required"
    singleton.add_argument("--taken", action="store_true")
    for case in (("--taken", {"required": True}), ("target", {})):
        try:
            only.add_argument(case[0], **case[1])
        except ValueError as error:
            assert str(error) == "mutually exclusive arguments must be optional"
        else:
            raise AssertionError("expected group member validation failure")
    try:
        only.add_argument("--new", "--taken")
    except argparse.ArgumentError as error:
        assert str(error) == "argument --new/--taken: conflicting option string: --taken"
    else:
        raise AssertionError("expected a duplicate alias error")
    only.add_argument("--new", action="store_true")
    assert singleton.format_usage() == "usage: tool [--taken] --new\n"
    assert error_message(singleton, ["--taken"]) == "one of the arguments --new is required"
    assert singleton.parse_args(["--new"]).new
    for case in (((True,), {}), ((), {"title": "choices"})):
        try:
            singleton.add_mutually_exclusive_group(*case[0], **case[1])
        except TypeError:
            pass
        else:
            raise AssertionError("expected a group creation argument error")


test_mutually_exclusive_groups()


def test_argument_groups():
    p = parser()
    first = p.add_argument_group("First")
    second = p.add_argument_group(title="Second", description="Defaults for %(prog)s.")
    p.add_argument_group("Omit")
    p.add_argument_group("Prose only", "Visible.")
    count = second.add_argument("-n", type=int, default="3", help="Count.")
    p.add_argument("before")
    first.add_argument("inside")
    first.add_argument("-q", action="store_true")
    p.add_argument("after")
    exclusive = p.add_mutually_exclusive_group(required=True)
    exclusive.add_argument("-x", action="store_true")
    exclusive.add_argument("-y", action="store_true")

    usage = "usage: tool [-n N] [-q] (-x | -y) before inside after\n"
    help_text = (usage
                 + "\npositional arguments:\n  before\n  after\n"
                 + "\noptions:\n  -x\n  -y\n"
                 + "\nFirst:\n  inside\n  -q\n"
                 + "\nSecond:\n  Defaults for tool.\n\n  -n N    Count.\n"
                 + "\nProse only:\n  Visible.\n")
    assert p.format_usage() == usage
    assert p.format_help() == help_text
    assert count.dest == "n" and count.default == "3"
    actual = p.parse_known_args(["a", "b", "c", "-y", "--extra"])
    assert actual[0] == argparse.Namespace(
        n=3, before="a", inside="b", after="c", q=False, x=False, y=True)
    assert actual[1] == ["--extra"]
    assert p.parse_args(["a", "b", "c", "-n", "5", "-x", "-q"]) == argparse.Namespace(
        n=5, before="a", inside="b", after="c", q=True, x=True, y=False)
    assert error_message(p, ["a", "b", "c"]) == "one of the arguments -x -y is required"
    assert error_message(p, ["a", "b", "c", "-x", "-y"]) == (
        "argument -y: not allowed with argument -x")
    assert error_message(p, ["a", "b", "-y"]) == "the following arguments are required: after"

    for case in ((first, "-x"), (p, "-q"), (second, "-q")):
        try:
            case[0].add_argument(case[1])
        except argparse.ArgumentError as error:
            assert "conflicting option string: " + case[1] in str(error)
        else:
            raise AssertionError("expected a duplicate option error")
    assert p.format_help() == help_text

    for case in ((("a", "b", "c"), {}), (("a",), {"title": "b"}), ((), {"unknown": True})):
        try:
            p.add_argument_group(*case[0], **case[1])
        except TypeError:
            pass
        else:
            raise AssertionError("expected a group creation argument error")
    try:
        first.add_argument_group("Nested")
    except ValueError as error:
        assert str(error) == "argument groups cannot be nested"
    else:
        raise AssertionError("expected nested group rejection")
    assert p.format_help() == help_text


def test_argument_group_headings():
    p = parser(epilog="End.")
    p.add_argument_group()
    p.add_argument_group(description=" \t ")
    p.add_argument_group().add_argument("-u", action="store_true")
    p.add_argument_group("").add_argument("-b", action="store_true")
    p.add_argument_group("Repeat", "")
    p.add_argument_group("Repeat").add_argument("-r", action="store_true")
    numeric = p.add_argument_group(17)
    expected = ("usage: tool [-u] [-b] [-r]\n\n  -u\n\n:\n  -b\n"
                + "\nRepeat:\n\nRepeat:\n  -r\n")
    assert p.format_help() == expected + "\nEnd.\n"

    numeric.description = " \t "
    assert p.format_help() == expected + "\n17:\n\nEnd.\n"
    numeric.description = 0
    try:
        p.format_help()
    except TypeError:
        pass
    else:
        raise AssertionError("expected non-string group description to fail during help")
    assert p.parse_args([]) == argparse.Namespace(u=False, b=False, r=False)


def test_argument_group_heading_callback():
    class ChangingHeading:
        def __str__(self):
            self.later.title = "Changed"
            self.later.description = "New description."
            return "First"

    p = parser()
    heading = ChangingHeading()
    p.add_argument_group(heading, "First description.")
    heading.later = p.add_argument_group("Original", "Old description.")
    start = "usage: tool\n\nFirst:\n  First description.\n"
    assert p.format_help() == start + "\nOriginal:\n  Old description.\n"
    assert p.format_help() == start + "\nChanged:\n  New description.\n"


test_argument_groups()
test_argument_group_headings()
test_argument_group_heading_callback()
