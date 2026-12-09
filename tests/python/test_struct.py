"""Independent byte fixtures and public API assertions for struct."""

import struct
from binascii import unhexlify
import sys


class Format(str):
    def __len__(self):
        raise AssertionError

    def __getitem__(self, key):
        raise AssertionError

    def encode(self, *args):
        raise AssertionError


class Payload(bytes):
    def __bytes__(self):
        raise AssertionError

    def __len__(self):
        raise AssertionError

    def __getitem__(self, key):
        raise AssertionError

    def decode(self, *args):
        raise AssertionError


class Number(int):
    def __index__(self):
        raise AssertionError

    def to_bytes(self, *args, **kwargs):
        raise AssertionError


def fixture(format, values, data):
    spec = struct.Struct(format=format)
    assert spec.size == struct.calcsize(format) == len(data)
    assert spec.pack(*values) == struct.pack(format, *values) == data
    assert spec.unpack(data) == struct.unpack(format, data) == values
    assert spec.unpack(Payload(data)) == values
    assert struct.unpack(format, bytearray(data)) == values


def raises(kind, call, *args, **kwargs):
    try:
        call(*args, **kwargs)
    except kind as exc:
        return str(exc)
    raise AssertionError


fixture(">B2h3xI", (171, -2, 258, 2309737967),
        b"\xab\xff\xfe\x01\x02\x00\x00\x00\x89\xab\xcd\xef")
fixture("<bH2xq", (-128, 4660, -2),
        b"\x80\x34\x12\x00\x00\xfe\xff\xff\xff\xff\xff\xff\xff")
fixture("!2H0I", (4660, 43981), b"\x12\x34\xab\xcd")
fixture(">Qq", ((1 << 64) - 1, -(1 << 63)),
        b"\xff\xff\xff\xff\xff\xff\xff\xff\x80\x00\x00\x00\x00\x00\x00\x00")
fixture(">2x 01H\t 0q\v 2x", (258,), b"\x00\x00\x01\x02\x00\x00")
fixture("x2b0x", (-1, 127), b"\x00\xff\x7f")
fixture("@2xB", (True,), b"\x00\x00\x01")
fixture("", (), b"")
fixture("@", (), b"")
fixture(" \t\n\r\v\f", (), b"")
fixture(">2x0x", (), b"\x00\x00")
assert struct.unpack(">B3xB", b"\x01abc\x02") == (1, 2)
native = b"\x02\x01" if sys.byteorder == "little" else b"\x01\x02"
fixture("=h", (258,), native)
assert struct.calcsize("=lL") == 8
assert struct.pack(Format(">H"), Number(258)) == b"\x01\x02"
assert struct.Struct(Payload(b">H")).format == ">H"
assert struct.pack(Payload(b">H"), 258) == b"\x01\x02"
assert struct.unpack(">B", b"\x01")[0].__class__ is int

spec = struct.Struct(">H")
assert raises(struct.error, spec.__init__, ">z") == "bad char in struct format"
assert spec.format == ">H" and spec.size == 2 and spec.pack(258) == b"\x01\x02"
raises(AttributeError, setattr, spec, "format", ">B")
raises(AttributeError, setattr, spec, "size", 1)
raises(AttributeError, delattr, spec, "size")
spec.__init__(format=b"<I")
assert spec.format == "<I" and spec.size == 4 and spec.pack(258) == b"\x02\x01\x00\x00"
raises(TypeError, spec.pack, value=1)
raises(TypeError, spec.unpack, buffer=b"\x00\x00\x00\x00")
raises(TypeError, struct.pack, format=">H")
raises(TypeError, struct.unpack, ">H", buffer=b"\x00\x00")
raises(TypeError, struct.calcsize, format=">H")

assert raises(struct.error, struct.pack, ">0z", "wrong") == "bad char in struct format"
assert raises(struct.error, struct.unpack, ">z", None) == "bad char in struct format"
assert raises(struct.error, struct.calcsize, ">z\x00") == "embedded null character"
assert raises(struct.error, struct.calcsize, ">2") == "repeat count given without format specifier"
assert raises(struct.error, struct.calcsize, ">2 H") == "bad char in struct format"
assert raises(struct.error, struct.calcsize, " >H") == "bad char in struct format"
assert raises(struct.error, struct.pack, ">H", "wrong", 0) == "pack expected 1 items for packing (got 2)"
assert raises(struct.error, struct.pack, ">HH", "wrong", -1) == "required argument is not an integer"
assert raises(struct.error, struct.pack, ">HH", -1, "wrong") == "'H' format requires 0 <= number <= 65535"
raises(TypeError, struct.unpack, ">H", [0, 1])
assert raises(struct.error, struct.unpack, ">H", b"") == "unpack requires a buffer of 2 bytes"
assert raises(struct.error, struct.unpack, ">H", b"123") == "unpack requires a buffer of 2 bytes"
raises(TypeError, struct.Struct, bytearray(b">H"))
invalid_text = ">z\x00\u00a0\u00e9H\u00e9"
for text in (invalid_text, Format(invalid_text)):
    try:
        struct.calcsize(text)
    except UnicodeEncodeError as exc:
        assert exc.encoding == "ascii"
        assert exc.object is text
        assert exc.start == 3 and exc.end == 5
    else:
        raise AssertionError

max_size = (1 << 63) - 1
assert struct.calcsize(">9223372036854775807x") == max_size
assert struct.Struct(">9223372036854775806xB").size == max_size
raises(OverflowError, struct.pack, ">9223372036854775807x")
assert raises(struct.error, struct.pack, ">9223372036854775806xB") == (
    "pack expected 1 items for packing (got 0)")
for text in (">9223372036854775808", ">9223372036854775808z",
             ">9223372036854775808x", ">9223372036854775807xx",
             ">1152921504606846976q", ">9223372036854775807Bx"):
    assert raises(struct.error, struct.calcsize, text) == "total struct size too long"


def buffer_fixture(pack_into, unpack_from, iter_unpack):
    original = b"abcdef"
    expected = b"a\x2a\x00\x00\x07f"
    for offset in (1, -5, True, Number(-5)):
        buf = bytearray(original)
        assert pack_into(buf, offset, 42, 7) is None
        assert buf == expected
        assert unpack_from(buf, offset) == (42, 7)
        assert unpack_from(Payload(expected), offset) == (42, 7)
    assert unpack_from(b"\x2a@@\x07extra") == (42, 7)
    assert raises(struct.error, pack_into) == "pack_into expected buffer argument"
    assert raises(struct.error, pack_into, None) == "pack_into expected offset argument"
    assert raises(struct.error, pack_into, None, None, 1) == (
        "pack_into expected 2 items for packing (got 1)")
    raises(TypeError, pack_into, original, None, 1, 2)
    raises(TypeError, pack_into, bytearray(), None, 1, 2)
    raises(TypeError, unpack_from, [])
    raises(TypeError, unpack_from, original, 1.0)
    raises(TypeError, pack_into, original, max_size + 1, 1, 2)
    raises(TypeError, unpack_from, [], max_size + 1)
    for offset in (-max_size - 2, max_size + 1):
        raises(IndexError, pack_into, bytearray(), offset, 1, 2)
        raises(OverflowError, unpack_from, original, offset)
    assert raises(struct.error, pack_into, bytearray(b"x"), -2, 1, 2) == (
        "no space to pack 4 bytes at offset -2")
    assert raises(struct.error, unpack_from, b"x", -2) == (
        "not enough data to unpack 4 bytes at offset -2")
    for offset in (-7, -max_size - 1):
        message = "offset " + str(offset) + " out of range for 6-byte buffer"
        assert raises(struct.error, pack_into, bytearray(original), offset, 1, 2) == message
        assert raises(struct.error, unpack_from, original, offset) == message
    buf = bytearray(original)
    assert raises(struct.error, pack_into, buf, max_size, "bad", -1) == (
        "pack_into requires a buffer of at least 9223372036854775811 bytes " +
        "for packing 4 bytes at offset 9223372036854775807 (actual buffer size is 6)")
    assert buf == original
    assert raises(struct.error, pack_into, buf, 1, 42, 256) == (
        "'B' format requires 0 <= number <= 255")
    assert buf == b"a\x2a\x00\x00\x00f"
    assert raises(struct.error, pack_into, buf, 1, "bad", 7) == (
        "required argument is not an integer")
    assert buf == b"a\x00\x00\x00\x00f"

    records = iter_unpack(Payload(b"\x01ab\x02\x03cd\x04"))
    assert iter(records) is records and records.__length_hint__() == 2
    assert next(records) == (1, 2) and records.__length_hint__() == 1
    assert next(records) == (3, 4) and records.__length_hint__() == 0
    raises(StopIteration, next, records)
    assert records.__length_hint__() == 0
    raises(StopIteration, next, records)
    assert list(iter_unpack(b"")) == []
    assert raises(struct.error, iter_unpack, b"abcde") == (
        "iterative unpacking requires a buffer of a multiple of 4 bytes")


def check_buffer_operations():
    def pack_record(*args):
        return struct.pack_into(">B2xB", *args)


    def unpack_record(*args):
        return struct.unpack_from(">B2xB", *args)


    def iter_records(*args):
        return struct.iter_unpack(">B2xB", *args)


    spec = struct.Struct(">B2xB")
    buffer_fixture(pack_record, unpack_record, iter_records)
    buffer_fixture(spec.pack_into, spec.unpack_from, spec.iter_unpack)
    assert spec.unpack_from(buffer=b"0\x01ab\x02", offset=1) == (1, 2)
    assert struct.unpack_from(">B2xB", buffer=b"0\x01ab\x02", offset=1) == (1, 2)
    raises(TypeError, struct.unpack_from, format=">B", buffer=b"x")
    raises(TypeError, struct.pack_into, ">B", buffer=bytearray(1), offset=0)
    raises(TypeError, spec.pack_into, buffer=bytearray(1), offset=0)
    raises(TypeError, struct.iter_unpack, ">B", buffer=b"x")
    raises(TypeError, spec.iter_unpack, buffer=b"")
    assert raises(struct.error, struct.pack_into, ">z", None, None) == "bad char in struct format"
    assert raises(struct.error, struct.unpack_from, ">z", None) == "bad char in struct format"
    assert raises(struct.error, struct.iter_unpack, ">z", None) == "bad char in struct format"
    assert raises(struct.error, struct.iter_unpack, ">0H", b"") == (
        "cannot iteratively unpack with a struct of length 0")
    zero = bytearray(b"x")
    assert struct.pack_into("", zero, len(zero)) is None
    assert struct.unpack_from("", zero, len(zero)) == ()
    assert struct.unpack_from("", zero, -len(zero)) == ()
    raises(struct.error, struct.pack_into, "", zero, len(zero) + 1)
    raises(struct.error, struct.unpack_from, "", zero, -len(zero) - 1)
    assert zero == b"x"

    # CPython's opposite-endian 64-bit encoder can write the truncated
    # failing field. CloverVM leaves it zero after the shared encoder fails.
    if sys.byteorder == "little":
        foreign = ">"
        truncated = b"\x80\x00\x00\x00\x00\x00\x00\x00"
    else:
        foreign = "<"
        truncated = b"\x00\x00\x00\x00\x00\x00\x00\x80"
    buf = bytearray(b"abcdefghij")
    raises(struct.error, struct.pack_into, foreign + "Bq", buf, 1, 42, 1 << 63)
    if sys.implementation.name == "clovervm":
        assert buf == b"a*" + bytes(8)
    else:
        assert buf == b"a*" + truncated

    if sys.implementation.name == "clovervm":
        class Index:
            def __index__(self):
                raise AssertionError

        raises(TypeError, struct.pack_into, ">B", zero, Index(), 1)
        raises(TypeError, struct.unpack_from, ">B", zero, Index())
        raises(TypeError, struct.iter_unpack, ">B", zero)
        assert zero == b"x"

        spec = struct.Struct(">H")
        records = spec.iter_unpack(b"\x00\x01\x00\x02")
        assert next(records) == (1,)
        spec.__init__(">B")
        assert list(records) == [(2,)]
        assert list(spec.iter_unpack(b"\x00\x01")) == [(0,), (1,)]


check_buffer_operations()


def check_byte_fields():
    for prefix in "<>!=":
        fixture(prefix + "2?2c0s4s0p4pBx",
                (False, True, b"A", b"\x80", b"", b"BC\x00\x00", b"", b"DE", 7),
                b"\x00\x01A\x80BC\x00\x00\x02DE\x00\x07\x00")
        assert struct.unpack(prefix + "2?", b"\x80\xff") == (True, True)
        assert struct.unpack(prefix + "?", b"\x00")[0] is False
        assert struct.pack(prefix + "4?", [], [0], 0, -1) == b"\x00\x01\x00\x01"

    fixture(">0?0c0s0p", (b"", b""), b"")
    fixture(">B0p0sB", (7, b"", b"", 9), b"\x07\x09")
    fixture(">1p", (b"",), b"\x00")
    fixture(">0c0?", (), b"")
    assert struct.pack(">c3s4p", Payload(b"A"), bytearray(b"BCDE"),
                       Payload(b"FG")) == b"ABCD\x02FG\x00"
    assert struct.pack(">3p", bytearray(b"ABC")) == b"\x02AB"
    assert struct.unpack(">4p", bytearray(b"\xffABC")) == (b"ABC",)
    assert struct.unpack(">1p", b"\xff") == (b"",)
    assert struct.pack(">0s0p1p", b"a", bytearray(b"b"), b"c") == b"\x00"
    assert struct.pack(">5s", b"A\x00B") == b"A\x00B\x00\x00"
    assert struct.pack(">2s", b"A\x00B") == b"A\x00"
    payload = bytes(255) + b"BCDEFG"
    assert struct.pack(">255p", payload) == b"\xfe" + payload[:254]
    assert struct.pack(">256p", payload) == b"\xff" + payload[:255]
    assert struct.pack(">260p", payload) == b"\xff" + payload[:259]
    assert struct.unpack(">260p", b"\xff" + payload[:259]) == (payload[:255],)

    for value in (b"", b"AB", bytearray(b"A"), "A", 65):
        assert raises(struct.error, struct.pack, ">c", value) == (
            "char format requires a bytes object of length 1")
    for code in "sp":
        for width in ("0", "1", "4"):
            for value in ("A", 65, None):
                assert raises(struct.error, struct.pack, ">" + width + code, value) == (
                    "argument for '" + code + "' must be a bytes object")
    assert raises(struct.error, struct.pack, ">0s0p", b"") == (
        "pack expected 2 items for packing (got 1)")
    assert raises(struct.error, struct.pack, ">0?0c", b"") == (
        "pack expected 0 items for packing (got 1)")
    assert raises(struct.error, struct.iter_unpack, ">0p0s", b"") == (
        "cannot iteratively unpack with a struct of length 0")
    assert list(struct.iter_unpack(">0p?0sc", b"\xffA\x00B")) == [
        (b"", True, b"", b"A"), (b"", False, b"", b"B")]
    assert struct.calcsize(">9223372036854775807s0p") == max_size
    for format in (">9223372036854775807?0s", ">9223372036854775807pB",
                   ">9223372036854775808s"):
        assert raises(struct.error, struct.calcsize, format) == "total struct size too long"


def check_field_writes():
    class Observe:
        def __init__(self, target, calls):
            self.target = target
            self.calls = calls

        def __bool__(self):
            assert self.target == b"<\x07" + bytes(10) + b">"
            self.calls.append("bool")
            self.target[3:11] = b"ABCDEFGH"
            return True

    class Length:
        def __init__(self, calls):
            self.calls = calls

        def __len__(self):
            self.calls.append("len")
            return 0

    class Fail:
        def __init__(self, target):
            self.target = target

        def __bool__(self):
            assert self.target == b"<\x07\x00\x00>"
            self.target[3] = 65
            raise ValueError("truth failed")

    class Resize:
        def __init__(self, target):
            self.target = target

        def __bool__(self):
            self.target.clear()
            return True

    spec = struct.Struct(">B?3s3p2xB")
    for offset in (1, -12):
        target = bytearray(b"<...........>")
        calls = []
        assert spec.pack_into(target, offset, 7, Observe(target, calls), b"x", b"", 66) is None
        assert target == b"<\x07\x01xBCDEFGHB>"
        assert spec.unpack_from(target, offset) == (7, True, b"xBC", b"EF", 66)
        assert calls == ["bool"]

    calls = []
    length = Length(calls)
    assert struct.pack(">0?2?", length, length) == b"\x00\x00"
    assert calls == ["len", "len"]
    for offset in (1, -4):
        target = bytearray(b"<...>")
        assert raises(ValueError, struct.pack_into, ">B?B", target, offset,
                      7, Fail(target), 9) == "truth failed"
        assert target == b"<\x07\x00A>"
        target = bytearray(b"<...>")
        raises(struct.error, struct.pack_into, ">BcB", target, offset, 7, b"xx", 9)
        assert target == b"<\x07\x00\x00>"
        target = bytearray(b"<...>")
        raises(struct.error, struct.pack_into, ">B0p2x", target, offset, 7, None)
        assert target == b"<\x07\x00\x00>"
    for case in (("s", b"ZZ\x00\x00E"), ("p", b"Z\x02Z\x00E")):
        target = bytearray(b"ABCDE")
        struct.pack_into(">B3" + case[0], target, 0, 90, target)
        assert target == case[1]

    target = bytearray(b"ABC")
    if sys.implementation.name == "clovervm":
        raises(IndexError, struct.pack_into, ">B?", target, 0, 7, Resize(target))
        assert target == b""
    else:
        raises(BufferError, struct.pack_into, ">B?", target, 0, 7, Resize(target))
        assert target == b"\x07\x00C"


def check_truth_overflow():
    class IntTruth(int):
        def __bool__(self):
            raise OverflowError("integer truth")

    class ObjectTruth:
        def __bool__(self):
            raise OverflowError("object truth")

    spec = struct.Struct(">B?B")
    try:
        spec.pack(7, IntTruth(1), 9)
    except struct.error as exc:
        assert str(exc) == "int too large to convert"
        assert getattr(exc, "__context__", None) is None
    else:
        raise AssertionError
    assert raises(OverflowError, spec.pack, 7, ObjectTruth(), 9) == "object truth"
    target = bytearray(b"<...>")
    assert raises(struct.error, spec.pack_into, target, 1, 7, IntTruth(1), 9) == (
        "int too large to convert")
    assert target == b"<\x07\x00\x00>"


def check_float_fields():
    class FloatPayload(float):
        def __float__(self):
            raise AssertionError

    fixture(">He2fd0e", (258, 1.5, -0.0, 1.25, -2.0),
            unhexlify("01023e00800000003fa00000c000000000000000"))
    for prefix in "<>!=":
        assert struct.calcsize(prefix + "2e3f4d") == 48
        assert struct.pack(prefix + "0e0f0d") == b""
        assert struct.unpack(prefix + "0e0f0d", b"") == ()
        for code in "efd":
            format = prefix + code
            wire = struct.pack(format, 1.25)
            assert struct.pack(format, FloatPayload(1.25)) == wire
            assert struct.pack(format, Number(1)) == struct.pack(format, True)
            assert struct.unpack(format, bytearray(wire))[0].__class__ is float
            assert raises(struct.error, struct.pack, format, 1 << 1024) == (
                "required argument is not a float")
            for value in ("1.5", b"1.5", bytearray(b"1.5"), None):
                assert raises(struct.error, struct.pack, format, value) == (
                    "required argument is not a float")

    for case in (
        (">e", "0x1.002p+0", "3c00"),
        (">e", "0x1.0020000000001p+0", "3c01"),
        (">e", "0x1.006p+0", "3c02"),
        (">e", "-0x1p-25", "8000"),
        (">e", "0x3p-25", "0002"),
        (">e", "0x1.ffcp-15", "0400"),
        (">e", "0x1.ffdfffffffffp+15", "7bff"),
        (">f", "0x1.000001p+0", "3f800000"),
        (">f", "0x1.000003p+0", "3f800002"),
        (">f", "-0x1p-150", "80000000"),
        (">f", "0x3p-150", "00000002"),
        (">f", "0x1.fffffep-127", "00800000"),
        (">f", "0x1.fffffefffffffp+127", "7f7fffff"),
        (">d", "0x1p-1074", "0000000000000001"),
        (">d", "-0x0p+0", "8000000000000000"),
        (">d", "0x1.fffffffffffffp+1023", "7fefffffffffffff"),
    ):
        assert struct.pack(case[0], float.fromhex(case[1])) == unhexlify(case[2])

    for case in (
        (">e", "7c00", "7ff0000000000000"),
        (">e", "fd55", "fff5540000000000"),
        (">f", "ff800000", "fff0000000000000"),
        (">f", "7f800001", "7ff0000020000000"),
        (">d", "fff0123456789abc", "fff0123456789abc"),
    ):
        wire = unhexlify(case[1])
        wide = unhexlify(case[2])
        assert struct.pack(">d", struct.unpack(case[0], wire)[0]) == wide
        assert struct.pack(case[0], struct.unpack(">d", wide)[0]) == wire
    tiny_nan = struct.unpack(">d", unhexlify("fff0000000000001"))[0]
    assert struct.pack(">e", tiny_nan) == unhexlify("fe00")
    assert struct.pack(">f", tiny_nan) == unhexlify("ffc00000")

    for case in (("e", 65520), ("f", 1 << 128)):
        code = case[0]
        spec = struct.Struct(">B" + code + "B")
        record = b"\x07" + bytes(spec.size - 1)
        for offset in (1, -(spec.size + 1)):
            target = bytearray(b"<" + bytes(spec.size) + b">")
            assert raises(OverflowError, spec.pack_into, target, offset,
                          7, -float(case[1]), 9) == (
                "float too large to pack with " + code + " format")
            assert target == b"<" + record + b">"
            assert raises(struct.error, spec.pack, 7, case[1], 9) == (
                "int too large to convert")
            assert spec.unpack_from(target, offset) == (7, 0.0, 0)

    spec = struct.Struct("!efd")
    wire = spec.pack(-0.0, 1.25, 3.5)
    assert list(spec.iter_unpack(wire + wire)) == [(-0.0, 1.25, 3.5), (-0.0, 1.25, 3.5)]


check_byte_fields()
check_field_writes()
check_truth_overflow()
check_float_fields()

if sys.implementation.name == "clovervm":
    over_storage = sys.maxsize + 1
    pad_format = ">" + str(over_storage) + "x"
    assert struct.calcsize(pad_format) == over_storage
    raises(OverflowError, struct.pack, pad_format)
    for text in ("bI", "@b0I", "@l", "s", "@?", "c", "@0p", "@n", "@f", "d", "@0e"):
        raises(struct.error, struct.calcsize, text)
    for call in (struct.Struct, struct.calcsize, struct.pack):
        assert raises(struct.error, call, b">\xff") == "bad char in struct format"
    assert raises(struct.error, struct.unpack, b">\xff", None) == "bad char in struct format"

    class Index:
        def __index__(self):
            raise AssertionError

    assert raises(struct.error, struct.pack, ">H", Index()) == "required argument is not an integer"

    padding_requests = []

    def record_padding(count):
        padding_requests.append(count)
        return bytes(count)

    padded = struct.Struct(">3xB4xB2x")
    struct.bytes = record_padding
    try:
        raises(struct.error, padded.pack, 1, "wrong")
        raises(struct.error, padded.pack, 1, 256)
        assert padding_requests == []
        assert padded.pack(1, 2) == b"\x00\x00\x00\x01\x00\x00\x00\x00\x02\x00\x00"
        assert padding_requests == [3, 4, 2]
    finally:
        del struct.bytes
