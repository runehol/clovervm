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



empty_metavar = parser()
empty_metavar.add_argument("hidden_usage_name", metavar="")
assert empty_metavar.format_usage() == "usage: tool\n"

first = argparse.Namespace()
second = argparse.Namespace()
first.cycle = first
assert first == first
try:
    repr(first)
except RecursionError:
    pass
else:
    raise AssertionError("expected recursive repr to fail")
first.cycle = [first]
second.cycle = [second]
try:
    first == second
except RecursionError:
    pass
else:
    raise AssertionError("expected recursive equality to fail")
del first.cycle
del second.cycle
assert repr(first) == "Namespace()" and first == second

mutated = argparse.Namespace()


class ChangesRepr:
    def __repr__(self):
        del mutated.other
        return "changed"


mutated.first = ChangesRepr()
mutated.other = 2
assert repr(mutated) == "Namespace(first=changed, other=2)"
assert "other" not in mutated

left = argparse.Namespace()
right = argparse.Namespace(first=1, other=3)


class ChangesEquality:
    def __eq__(self, other):
        del left.other
        return True


left.first = ChangesEquality()
left.other = 3
assert left == right
assert "other" not in left

display = []


class Label:
    def __init__(self, name):
        self.name = name

    def __str__(self):
        display.append(self.name)
        return self.name


def make_label(token):
    return Label(token)


choice_order = parser()
choice_order.add_argument("--label", type=make_label, choices=[Label("allowed")])
display.clear()
assert error_message(choice_order, ["--label", "rejected"]) == (
    "argument --label: invalid choice: 'rejected' (choose from 'allowed')")
assert display == ["rejected", "allowed"]

mutable_action_parser = parser()


def redirect_destination(token):
    mutable_action.dest = "new"
    return token


mutable_action = mutable_action_parser.add_argument("--old", type=redirect_destination)
assert mutable_action_parser.parse_args(["--old", "v"]) == (
    argparse.Namespace(old=None, new="v"))

mutable_default_parser = parser()


def redirect_default_destination(token):
    mutable_default.dest = "new"
    return token + "!"


mutable_default = mutable_default_parser.add_argument(
    "--old", type=redirect_default_destination, default="v")
assert mutable_default_parser.parse_args([]) == argparse.Namespace(old="v!")

mutable_schema_parser = parser()


def add_positional(token):
    mutable_schema_parser.add_argument("suffix")
    return token


mutable_schema_parser.add_argument("--trigger", type=add_positional)
assert error_message(mutable_schema_parser, ["--trigger", "v", "w"]) == (
    "the following arguments are required: suffix")
assert mutable_schema_parser.parse_args(["w"]).suffix == "w"


class InvalidOption(str):
    def __getitem__(self, index):
        raise RuntimeError("cannot index spelling")


registration = parser()
try:
    registration.add_argument(InvalidOption("-x"))
except RuntimeError as error:
    assert str(error) == "cannot index spelling"
else:
    raise AssertionError("expected spelling validation failure")
assert error_message(registration, ["-x"]) == "unrecognized arguments: -x"

explicit_defaults = parser()
explicit_defaults.add_argument("--mode", action=None, const=None)
explicit_defaults.add_argument("target", const=None)
assert explicit_defaults.parse_args(["--mode", "fast", "path"]) == (
    argparse.Namespace(mode="fast", target="path"))


class InvalidValue:
    def __init__(self):
        self.__name__ = None

    def __call__(self, token):
        raise ValueError("invalid input")


invalid_value = parser()
invalid_value.add_argument("--value", type=InvalidValue())
assert error_message(invalid_value, ["--value", "bad"]) == (
    "argument --value: invalid None value: 'bad'")


class ChangesChoices:
    def __str__(self):
        mutable_choices.choices = ["new"]
        return "bad"


def change_choices(token):
    return ChangesChoices()


mutable_choices_parser = parser()
mutable_choices = mutable_choices_parser.add_argument(
    "--value", type=change_choices, choices=["old"])
assert error_message(mutable_choices_parser, ["--value", "bad"]) == (
    "argument --value: invalid choice: 'bad' (choose from 'new')")


def change_cardinality(token):
    last.nargs = changed_nargs
    return token


match_first = parser()
match_first.add_argument("first", type=change_cardinality)
last = match_first.add_argument("last")
changed_nargs = "*"
n = argparse.Namespace()
assert error_message(match_first, ["a", "b", "c"], n) == "unrecognized arguments: c"
assert n.last == ["b"]
changed_nargs = None
assert match_first.parse_args(["a", "b", "c"]).last == ["b", "c"]


def change_required(token):
    tail.required = True
    return token


zero_tokens = parser()
zero_tokens.add_argument("first", type=change_required)
tail = zero_tokens.add_argument("tail", nargs="?")
assert zero_tokens.parse_args(["a"]).tail is None


def test_group_callback_order():
    p = parser()
    group = p.add_mutually_exclusive_group(required=True)
    group.add_argument("-a", action="store_true", default=True, dest="mode")
    calls = []
    default = object()
    ns = argparse.Namespace(mode=False)

    def convert(token):
        calls.append((token, ns.mode))
        if token == "bad":
            raise argparse.ArgumentTypeError("converter rejected input")
        if token == "other":
            return token
        return default

    group.add_argument("-b", type=convert, choices=[default], default=default)
    assert p.parse_args(["-b", "same"], ns).b is default
    assert calls == [("same", False)]
    calls.clear()
    assert error_message(p, ["-ab"], ns) == "argument -b: expected one argument"
    assert calls == [] and ns.mode is False
    assert error_message(p, ["-ab=same"], ns) == "argument -b: not allowed with argument -a"
    assert calls == [("same", True)] and ns.mode is True and ns.b is default
    # The converter returns the default object while the supplied namespace
    # holds a different value. A conflict must leave that value in place.
    ns.b = "supplied"
    assert error_message(p, ["-a", "-b", "same"], ns) == (
        "argument -b: not allowed with argument -a")
    assert ns.b == "supplied"
    assert error_message(p, ["-a", "-b", "bad"], ns) == (
        "argument -b: converter rejected input")
    assert error_message(p, ["-a", "-b", "other"], ns).startswith(
        "argument -b: invalid choice: 'other'")
    assert calls == [("same", True), ("same", True), ("bad", True), ("other", True)]
    p.add_argument("--late", type=convert, default="bad")
    assert error_message(p, []) == "argument --late: converter rejected input"


def test_group_membership_during_callback():
    p = parser()
    group = p.add_mutually_exclusive_group(required=True)
    group.add_argument("-a", action="store_true")
    p.add_argument("-x", action="store_true")

    def register(token):
        group.add_argument("-b", action="store_true")
        return token

    p.add_argument("--register", type=register)
    # The cluster is classified using its first flag. Its suffix resolves
    # after registration and can satisfy the live required group.
    result = p.parse_args(["--register", "now", "-xb"])
    assert result.x and result.b and not result.a
    assert error_message(p, ["-ab"]) == "argument -b: not allowed with argument -a"

    p = parser()
    group = p.add_mutually_exclusive_group(required=True)
    group.add_argument("-a", action="store_true")
    p.add_argument("--register", type=register)
    # The new flag was absent from this parse's conflict snapshot.
    result = p.parse_args(["--register", "now", "-ab"])
    assert result.a and result.b

    p = parser()
    p.add_argument("-x", action="store_true")

    def register_group(token):
        new_group = p.add_mutually_exclusive_group(required=True)
        new_group.add_argument("-b", action="store_true")
        return token

    p.add_argument("--register", type=register_group)
    assert p.parse_args(["--register", "now", "-xb"]).b


def test_group_presence_after_option_mutation():
    p = parser()
    group = p.add_mutually_exclusive_group(required=True)
    group.add_argument("-a", action="store_true")

    def change_options(token):
        if token != "explicit":
            flag.option_strings.clear()
        return token

    flag = group.add_argument("-b", nargs="?", const="fallback", type=change_options)
    assert error_message(p, ["-b"]) == "one of the arguments -a b is required"
    flag.option_strings.append("-b")
    result = p.parse_args(["-b", "-a"])
    assert result.a and result.b == "fallback"
    flag.option_strings.append("-b")
    assert error_message(p, ["-b", "explicit", "-b", "-a"]) == (
        "argument -a: not allowed with argument b")
    flag.option_strings.append("-b")
    assert error_message(p, ["-b", "clear", "-a"]) == (
        "argument -a: not allowed with argument b")


def test_group_usage_after_metadata_mutation():
    p = parser()
    group = p.add_mutually_exclusive_group()
    only = group.add_argument("-x", action="store_true")
    only.required = True
    assert p.format_usage() == "usage: tool -x\n"
    assert error_message(p, []) == "the following arguments are required: -x"

    class Choice:
        def __init__(self, group):
            self.group = group

        def __str__(self):
            self.group.required = True
            return "choice"

    group.add_argument("-y", choices=[Choice(group)])
    group.required = False
    assert p.format_usage() == "usage: tool [-x | -y {choice}]\n"
    assert p.format_usage() == "usage: tool (-x | -y {choice})\n"


test_group_callback_order()
test_group_membership_during_callback()
test_group_presence_after_option_mutation()
test_group_usage_after_metadata_mutation()
