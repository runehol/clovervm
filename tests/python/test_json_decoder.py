# Shared regression tests for the JSONDecoder subset in CPython 3.14 and CloverVM.

import json


def raises(exception_type, function, *args):
    try:
        function(*args)
    except exception_type as error:
        return error
    assert False


def check_error(function, text, msg, pos, line, col, *args):
    error = raises(json.JSONDecodeError, function, text, *args)
    assert error.msg == msg
    assert error.doc is text
    assert (error.pos, error.lineno, error.colno) == (pos, line, col)


decoder = json.JSONDecoder()
assert "JSONDecoder" in json.__all__
assert decoder.decode(s="\t \r\n[1, null]\t \r\n") == [1, None]
assert decoder.raw_decode(s="xtrue false", idx=1) == (True, 5)
assert decoder.raw_decode("true \nfalse") == (True, 4)
assert decoder.raw_decode("01") == (0, 1)
assert decoder.raw_decode("1e+") == (1, 1)
assert decoder.raw_decode("x1", True) == (1, 2)
assert decoder.raw_decode("1", False) == (1, 1)


class Text(str):
    def __getitem__(self, key):
        raise AssertionError("index override")

    def __str__(self):
        raise AssertionError("str override")


class Offset(int):
    def __int__(self):
        raise AssertionError("int override")

    def __index__(self):
        raise AssertionError("index override")

    def __lt__(self, other):
        raise AssertionError("comparison override")


text = Text(chr(233) + chr(119070) + '\n"ok" remainder')
assert decoder.raw_decode(text, Offset(3)) == ("ok", 7)
assert decoder.decode(Text(" 5 ")) == 5


class DecodedPair(tuple):
    def __getitem__(self, index):
        raise AssertionError("index override")


class OverriddenRawDecoder(json.JSONDecoder):
    def raw_decode(self, s, idx=0):
        assert s == " \tx "
        assert idx == 2
        return DecodedPair(("override", idx + 1))


assert OverriddenRawDecoder().decode(" \tx ") == "override"


class RawDecoderWithEnd(json.JSONDecoder):
    def __init__(self, end):
        self.end = end

    def raw_decode(self, s, idx=0):
        return "override", self.end


for end in (-1, 10, -(2**63), 2**63 - 1, Offset(-1), True):
    assert RawDecoderWithEnd(end).decode("") == "override"
assert RawDecoderWithEnd(-1).decode(" \t\r\n") == "override"
check_error(RawDecoderWithEnd(-1).decode, "x", "Extra data", 0, 1, 1)
check_error(RawDecoderWithEnd(-1).decode, " \tx", "Extra data", 2, 1, 3)
for end in (None, 0.0, "0"):
    raises(TypeError, RawDecoderWithEnd(end).decode, "")
for end in (2**63, -(2**63) - 1):
    raises(OverflowError, RawDecoderWithEnd(end).decode, "")

check_error(decoder.raw_decode, " 1", "Expecting value", 0, 1, 1)
check_error(decoder.raw_decode, "", "Expecting value", 0, 1, 1)
check_error(decoder.decode, "\t \r\n", "Expecting value", 4, 2, 1)
check_error(decoder.decode, "\n" + chr(160) + "0", "Expecting value", 1, 2, 1)
check_error(decoder.decode, "0\n \ttrue", "Extra data", 4, 2, 3)
check_error(decoder.raw_decode, chr(233) + chr(119070) + "\n[1,]",
            "Illegal trailing comma before end of array", 5, 2, 3, 3)

bom_text = chr(65279) + "0"
check_error(decoder.decode, bom_text, "Expecting value", 0, 1, 1)
check_error(decoder.raw_decode, bom_text, "Expecting value", 0, 1, 1)
check_error(json.loads, bom_text,
            "Unexpected UTF-8 BOM (decode using utf-8-sig)", 0, 1, 1)
assert decoder.raw_decode(bom_text, 1) == (0, 2)

for idx in (1, 2, 2**63 - 1):
    check_error(decoder.raw_decode, "0", "Expecting value", idx, 1, idx + 1, idx)
for idx in (-1, -(2**63)):
    assert str(raises(ValueError, decoder.raw_decode, "0", idx)) == (
        "idx cannot be negative"
    )
for idx in (2**63, -(2**63) - 1):
    raises(OverflowError, decoder.raw_decode, "0", idx)
raises(OverflowError, decoder.raw_decode, b"0", 2**63)
for idx in (None, 0.0, "0"):
    raises(TypeError, decoder.raw_decode, "0", idx)
for bad in (None, 1, b"0", bytearray(b"0")):
    raises(TypeError, decoder.decode, bad)
    raises(TypeError, decoder.raw_decode, bad)
raises(TypeError, decoder.raw_decode, b"0", -1)
raises(TypeError, json.JSONDecoder, None)
raises(TypeError, decoder.decode)
raises(TypeError, decoder.raw_decode, "0", 0, 0)

events = []


class FalseOption:
    def __init__(self, name):
        self.name = name

    def __bool__(self):
        events.append(self.name)
        return False


default_numbers = json.JSONDecoder(parse_int=FalseOption("int"),
                                   parse_float=FalseOption("float"))
assert events == ["float", "int"]
assert default_numbers.decode("[1, 2.0]") == [1, 2.0]
assert default_numbers.raw_decode("3") == (3, 1)
assert events == ["float", "int"]
events.clear()


def parse_int(token):
    events.append("int:" + token)
    return token


def parse_float(token):
    events.append("float:" + token)
    return token


def object_hook(obj):
    if "again" in obj:
        decoded = hooked.raw_decode(":-0 next", 1)
        assert decoded[1] == 3
        obj["again"] = decoded[0]
    events.append(obj)
    return obj


hooked = json.JSONDecoder(object_hook=object_hook, parse_float=parse_float,
                          parse_int=parse_int)
source = '[{"again":1,"key":2,"key":3.50E+1},{}]'
expected = [{"again": "-0", "key": "3.50E+1"}, {}]
for case in ((hooked.decode, expected),
             (hooked.raw_decode, (expected, len(source)))):
    events.clear()
    assert case[0](source) == case[1]
    assert events == ["int:1", "int:2", "float:3.50E+1", "int:-0",
                      expected[0], expected[1]]
events.clear()
assert hooked.raw_decode("1 2") == ("1", 1)
assert events == ["int:1"]
events.clear()
check_error(hooked.decode, "1 2", "Extra data", 2, 1, 3)
assert events == ["int:1"]

failure = KeyError("hook")


def fail(token):
    raise failure


def stop(token):
    raise StopIteration(7)


failing = json.JSONDecoder(object_hook=fail, parse_int=fail, parse_float=fail)
stopping = json.JSONDecoder(object_hook=stop, parse_int=stop, parse_float=stop)
for text in ("{}", "42", "1.0"):
    assert raises(KeyError, failing.decode, text) is failure
    assert raises(KeyError, failing.raw_decode, text) is failure
    check_error(stopping.decode, text, "Expecting value", 7, 1, 8)
    check_error(stopping.raw_decode, text, "Expecting value", 7, 1, 8)
assert failing.raw_decode("Infinity") == (float("inf"), 8)

diagnostic_calls = []


class DiagnosticText(str):
    def count(self, sub, start, end):
        diagnostic_calls.append(end)
        if len(diagnostic_calls) == 1:
            raise StopIteration(7)
        return 0


for case in (("x", 0), ("[x]", 1), ("-", 0), ("-x", 0)):
    diagnostic_calls.clear()
    error = raises(StopIteration, decoder.raw_decode, DiagnosticText(case[0]))
    assert error.value == 7
    assert diagnostic_calls == [case[1]]

diagnostic_calls.clear()
check_error(decoder.raw_decode, DiagnosticText('"'), "Expecting value", 7, 1, 8)
assert diagnostic_calls == [0, 7]


def test_pairs_and_constants():
    calls = []

    def parse_constant(token):
        calls.append(token)
        return ("constant", token)

    def pairs_hook(pairs):
        calls.append(pairs)
        return ("object", pairs)

    def unexpected_dict(obj):
        raise AssertionError("object_hook must yield to object_pairs_hook")

    options = {"parse_constant": parse_constant, "object_pairs_hook": pairs_hook,
               "object_hook": unexpected_dict}
    decoder = json.JSONDecoder(**options)
    doc = '{"z":NaN,"a":{},"z":[Infinity,-Infinity,null,true,false,"NaN",1,2.5,1e999]}'
    pairs = [
        ("z", ("constant", "NaN")),
        ("a", ("object", [])),
        ("z", [("constant", "Infinity"), ("constant", "-Infinity"),
               None, True, False, "NaN", 1, 2.5, float("inf")]),
    ]
    expected = ("object", pairs)
    expected_calls = ["NaN", [], "Infinity", "-Infinity", pairs]
    assert json.loads(doc, **options) == expected
    assert calls == expected_calls
    calls.clear()
    assert decoder.decode(" " + doc + " ") == expected
    assert calls == expected_calls
    calls.clear()
    assert decoder.raw_decode("x" + doc + " trailing", 1) == (expected, 1 + len(doc))
    assert calls == expected_calls

    calls.clear()
    assert decoder.raw_decode("xNaN!", 1) == (("constant", "NaN"), 4)
    check_error(decoder.decode, " NaN!", "Extra data", 4, 1, 5)
    assert calls == ["NaN", "NaN"]
    calls.clear()
    check_error(decoder.raw_decode, " NaN!", "Expecting value", 0, 1, 1)
    for bad in ("nan", "NAN", "infinity", "-infinity", "+Infinity"):
        check_error(decoder.decode, bad, "Expecting value", 0, 1, 1)
    check_error(decoder.decode, '{"x":1,}', "Illegal trailing comma before end of object",
                6, 1, 7)
    assert calls == []


def test_pairs_and_constant_options():
    events.clear()
    decoder = json.JSONDecoder(parse_float=FalseOption("float"),
                               parse_int=FalseOption("int"),
                               parse_constant=FalseOption("constant"),
                               object_pairs_hook=FalseOption("pairs"))
    assert events == ["float", "int", "constant"]
    assert decoder.decode("Infinity") == float("inf")
    assert decoder.raw_decode("-Infinity") == (float("-inf"), 9)
    raises(TypeError, decoder.decode, "{}")
    assert events == ["float", "int", "constant"]
    assert json.loads("Infinity", parse_constant=0) == float("inf")
    assert json.loads("[]", object_pairs_hook=0, parse_constant=1) == []
    assert json.loads('{"z":1,"z":2}', object_pairs_hook=None) == {"z": 2}

    for case in (("object_pairs_hook", "[{}]"), ("parse_constant", "[NaN]")):
        option = case[0]
        text = case[1]
        failing_options = {option: fail}
        failing = json.JSONDecoder(**failing_options)
        stopping = json.JSONDecoder(**{option: stop})

        def loads_with_failure():
            return json.loads(text, **failing_options)

        assert raises(KeyError, loads_with_failure) is failure
        assert raises(KeyError, failing.decode, text) is failure
        assert raises(KeyError, failing.raw_decode, text) is failure
        check_error(stopping.decode, text, "Expecting value", 7, 1, 8)
        check_error(stopping.raw_decode, text, "Expecting value", 7, 1, 8)


test_pairs_and_constants()
test_pairs_and_constant_options()
