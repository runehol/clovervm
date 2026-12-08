"""Exercise the textwrap helpers against CPython 3.14.10 behavior."""

from textwrap import dedent, indent, shorten


def check_indent():
    text = "a\r\n \u2028\r\xa0\x85b\x1c\v\fc\n"
    assert indent(text=text, prefix=">", predicate=None) == (
        ">a\r\n \u2028\r\xa0\x85>b\x1c\v\f>c\n"
    )
    seen = []
    truth_checks = []

    class Selection:
        def __init__(self, seen, truth_checks):
            self.seen = seen
            self.truth_checks = truth_checks

        def __bool__(self):
            call_count = len(self.seen)
            self.truth_checks.append(call_count)
            return call_count % 2 == 1

    def select(line):
        seen.append(line)
        return Selection(seen, truth_checks)

    assert indent(text, ">", select) == (
        ">a\r\n \u2028>\r\xa0\x85>b\x1c\v>\fc\n"
    )
    assert seen == ["a\r\n", " \u2028", "\r", "\xa0\x85", "b\x1c", "\v", "\f", "c\n"]
    assert truth_checks == [1, 2, 3, 4, 5, 6, 7, 8]
    assert indent("", None, 1) == ""
    assert indent("\x1f\u202f", None) == "\x1f\u202f"
    assert indent("last", ">", select) == ">last"

    failure = ValueError("callback failed")
    seen = []

    def fail_on_second(line):
        seen.append(line)
        if len(seen) == 2:
            raise failure
        return True

    try:
        indent("a\nb\nc", None, fail_on_second)
    except ValueError as error:
        assert error is failure
        assert seen == ["a\n", "b\n"]
    else:
        assert False, "callback failure must precede prefix validation"

    try:
        indent("a", None)
    except TypeError:
        pass
    else:
        assert False, "a selected non-string prefix is rejected"

    try:
        indent("a", ">", 1)
    except TypeError:
        pass
    else:
        assert False, "a noncallable predicate is rejected when called"


def check_dedent():
    assert dedent("") == ""
    assert dedent(" \t\r\n\x1f\xa0\u202f\n  ") == "\n\n"
    assert dedent(text="  a\r\n \r\n  b\r\n") == "a\r\n\nb\r\n"
    assert dedent(" \tA\n  B\n") == "\tA\n B\n"
    assert dedent("\tA\n B\n") == "\tA\n B\n"
    assert dedent("\t a\n\t  b") == "a\n b"
    assert dedent("  a\u2028  b\r  c\n  d") == "a\u2028  b\r  c\nd"
    assert dedent("  \u2003a\n  b") == "\u2003a\nb"
    assert dedent("  a\n\u2003b") == "  a\n\u2003b"
    assert dedent("".ljust(2048) + "a\n b\n" + "".ljust(2048, "\u2003")) == (
        "".ljust(2047) + "a\nb\n"
    )

    try:
        dedent(b"  bytes")
    except TypeError:
        pass
    else:
        assert False, "dedent requires string text"


def check_shorten():
    text = "  a\x1fb\x85c\xa0d\u2003e\u202f  "
    assert shorten(text=text, width=9) == "a b c d e"
    assert shorten(text, 8, placeholder=" ..") == "a b c .."
    assert shorten("a b c", 2, placeholder="\u2003..") == ".."
    assert shorten("first", 4, placeholder="") == "firs"
    assert shorten("before after", 10, initial_indent=">", placeholder=" ..") == ">before .."
    assert shorten("go.\tnow here", 16, fix_sentence_endings=True) == "go.  now here"
    assert shorten("   ", 5) == ""
    assert shorten("".ljust(2048, "\xa0") + "".ljust(2048, "a") + "\u2003b", 5) == "[...]"

    try:
        shorten("", 4)
    except ValueError:
        pass
    else:
        assert False, "the placeholder must fit even for empty input"

    try:
        shorten("", 0, placeholder="")
    except ValueError:
        pass
    else:
        assert False, "width must be positive"

    try:
        shorten("", 6, max_lines=1)
    except TypeError:
        pass
    else:
        assert False, "shorten fixes the line limit"


check_indent()
check_dedent()
check_shorten()
