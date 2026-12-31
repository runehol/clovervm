import gzip
import struct
import time
import zlib
from binascii import crc32


def raises(expected, function, *args, **kwargs):
    try:
        function(*args, **kwargs)
    except expected as error:
        return error
    assert False, "expected an exception"


def test_compress():
    payload = b"gzip payload" + bytes(4096)
    default = gzip.compress(data=payload)
    assert default == gzip.compress(payload, compresslevel=6, mtime=0)
    for case in ((-1, 0), (0, 4), (1, 4), (6, 0), (9, 2)):
        level = case[0]
        extra_flags = case[1]
        result = gzip.compress(bytearray(payload), level, mtime=123.75)
        assert result[:10] == (b"\x1f\x8b\x08\x00\x7b\x00\x00\x00"
                               + bytes([extra_flags, 255]))
        assert struct.unpack("<II", result[-8:]) == (crc32(payload), len(payload))
        assert gzip.decompress(result) == payload
    for stamp in (-1, 2**32, float("nan"), float("inf")):
        assert gzip.compress(payload, mtime=stamp) == default
    maximum = gzip.compress(payload, mtime=2**32 - 0.5)
    assert maximum[4:8] == b"\xff\xff\xff\xff"
    before = int(time.time())
    stamped = gzip.compress(payload, mtime=None)
    assert before <= int.from_bytes(stamped[4:8], "little") <= int(time.time())
    raises(TypeError, gzip.compress, payload, 6, 0)
    raises(TypeError, gzip.compress, payload, mtime="bad")
    raises(TypeError, gzip.compress, payload, 1.0)
    raises(OverflowError, gzip.compress, payload, 2**31)
    raises(zlib.error, gzip.compress, payload, 10, mtime="bad")


def test_members():
    first = gzip.compress(b"one")
    second = gzip.compress(b"two", 1)
    empty = gzip.compress(b"")
    assert gzip.decompress(b"") == b""
    assert gzip.decompress(data=first + empty + second) == b"onetwo"
    assert gzip.decompress(bytearray(first + b"\0\0" + second + b"\0")) == b"onetwo"
    many_members = []
    expected = b""
    for _ in range(64):
        many_members.append(first)
        expected += b"one"
    assert gzip.decompress(b"".join(many_members)) == expected
    exact_capacity = bytes(16384)
    large = bytes(40000)
    assert gzip.decompress(gzip.compress(exact_capacity) + second) == exact_capacity + b"two"
    assert gzip.decompress(first + gzip.compress(large)) == b"one" + large
    assert issubclass(gzip.BadGzipFile, OSError)
    raises(TypeError, gzip.decompress, "gzip")
    for malformed in (b"\0", b"\0" + first, first + b"\0junk", b"\x1f"):
        raises(gzip.BadGzipFile, gzip.decompress, malformed)
    for cut in (2, 9, 11, len(first) - 8, len(first) - 1):
        raises(EOFError, gzip.decompress, second + first[:cut])
    raises(zlib.error, gzip.decompress, second + first[:10] + b"\x07" + first[11:])
    bad_crc = first[:-8] + bytes(8)
    bad_size = first[:-4] + bytes(4)
    assert str(raises(gzip.BadGzipFile, gzip.decompress, second + bad_crc)) == "CRC check failed"
    assert str(raises(gzip.BadGzipFile, gzip.decompress, second + bad_size)) == "Incorrect length of data produced"
    raises(gzip.BadGzipFile, gzip.decompress, first[:2] + b"\x07" + first[3:])


def test_padding_and_empty_members():
    first = gzip.compress(b"one")
    empty = gzip.compress(b"")
    padding = bytes(4099)
    assert gzip.decompress(first + padding) == b"one"
    assert gzip.decompress(bytearray(first + padding + empty + bytes(4096))) == b"one"
    assert gzip.decompress(empty + padding + empty) == b""
    assert gzip.decompress(empty + padding + first) == b"one"
    raises(gzip.BadGzipFile, gzip.decompress, first + padding + b"junk")
    raises(gzip.BadGzipFile, gzip.decompress, padding + first)
    bad_empty = empty[:-8] + b"\x01" + empty[-7:]
    raises(gzip.BadGzipFile, gzip.decompress, first + padding + bad_empty)


def test_optional_header():
    member = gzip.compress(b"payload")
    # All defined flags and three reserved bits.
    header = member[:3] + b"\xff" + member[4:10] + b"\x03\0xyzname\0comment\0"
    check = crc32(header) & 65535
    stream = header + check.to_bytes(2, "little") + member[10:]
    assert gzip.decompress(member + b"\0" + stream) == b"payloadpayload"
    assert gzip.decompress(bytearray(stream)) == b"payload"
    bad_check = (check ^ 1).to_bytes(2, "little")
    raises(gzip.BadGzipFile, gzip.decompress, header + bad_check + member[10:])
    for cut in (10, 11, 12, 14, 16, 22, len(header), len(header) + 1):
        raises(EOFError, gzip.decompress, stream[:cut])


test_compress()
test_members()
test_padding_and_empty_members()
test_optional_header()
