# Shared string-lexer regressions checked against CPython 3.14.10.
from shlex import shlex


lex = shlex(instream="one\n# skip\ntwo", infile="example", posix=True)
assert iter(lex) is lex
assert lex.infile == "example"
assert lex.eof is None and lex.lineno == 1
assert next(lex) == "one"
assert lex.lineno == 2
assert lex.get_token() == "two"
assert lex.lineno == 3
assert lex.get_token() is None
assert lex.get_token() is None
assert list(lex) == []

marker = object()
assert lex.push_token(tok=marker) is None
lex.push_token("")
assert next(lex) == ""
assert next(lex) is marker
assert list(lex) == []
lex.push_token(None)
lex.push_token("again")
assert list(lex) == ["again"]

assert list(shlex("caf\u00e9 a#skip\nb '' a'b c'd")) == [
    "caf", "\u00e9", "ab", "''", "a'b", "c'd",
]
assert list(shlex("caf\u00e9 a#skip\nb '' a'b c'd", posix=True)) == [
    "caf\u00e9", "a", "b", "", "ab cd",
]
assert list(shlex(r'''a\ b "a\$b\"c" 'a\b' ''""''', posix=True)) == [
    "a b", 'a\\$b"c', "a\\b", "",
]
lex = shlex("a# bare CR\rb")
assert lex.eof == ""
assert lex.get_token() == "a"
assert lex.lineno == 2
assert lex.get_token() == ""
assert lex.get_token() == ""
assert list(lex) == []

for case in (("'", False, "No closing quotation"),
             ('"', True, "No closing quotation"),
             ("\\", True, "No escaped character"),
             ('"a\\', True, "No escaped character")):
    lex = shlex("first " + case[0], posix=case[1])
    assert lex.get_token() == "first"
    for attempt in range(2):
        lex.push_token("before error")
        assert next(lex) == "before error"
        try:
            next(lex)
            assert False
        except ValueError as error:
            assert str(error) == case[2]

lex = shlex("first !skip\nsecond:third-fourth")
assert lex.get_token() == "first"
lex.commenters = "!"
lex.whitespace += ":"
lex.wordchars += "-"
assert list(lex) == ["second", "third-fourth"]

lex = shlex("!a~!b~?c! d~ e", posix=True)
lex.quotes = "!"
lex.escape = "~"
lex.escapedquotes = "!"
assert list(lex) == ["a!b~?c", "d e"]

lex = shlex("!a! z", posix=True)
lex.quotes = "!"
lex.escape = "!"
assert list(lex) == ["a", "z"]

for punctuation in (False, "-"):
    lex = shlex("a-b", punctuation_chars=punctuation)
    assert lex.get_token() == "a"
    lex.whitespace += "-"
    lex.push_token("first")
    lex.push_token("second")
    if punctuation:
        assert list(lex) == ["second", "first", "b"]
    else:
        assert list(lex) == ["second", "first", "-", "b"]

lex = shlex("a && b;c,d", None, True, True)
lex.whitespace_split = True
assert lex.punctuation_chars == "();<>|&"
assert list(lex) == ["a", "&&", "b", ";", "c,d"]
try:
    lex.punctuation_chars = "|"
    assert False
except AttributeError:
    pass

lex = shlex("a_b__c foo-bar", punctuation_chars="_")
assert "_" not in lex.wordchars
assert list(lex) == ["a", "_", "b", "__", "c", "foo-bar"]
lex = shlex("first a-b\x00c", posix=True)
assert next(lex) == "first"
lex.whitespace_split = True
assert list(lex) == ["a-b\x00c"]


class StoredString(str):
    def __len__(self):
        raise AssertionError("lexer must use the stored length")

    def __getitem__(self, index):
        raise AssertionError("lexer must use stored characters")

    def find(self, substring, start=0):
        raise AssertionError("lexer must skip comments in the stored string")


assert list(shlex(StoredString("a#skip\nb"), posix=True)) == ["a", "b"]

try:
    shlex("text", unknown=True)
    assert False
except TypeError:
    pass
