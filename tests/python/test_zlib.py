import zlib


class Payload(bytes):
    def __len__(self):
        raise AssertionError("length hook")

    def __getitem__(self, key):
        raise AssertionError("index hook")


class Level(int):
    def __index__(self):
        raise AssertionError("index hook")


def rejects(kind, function, *args, **kwargs):
    try:
        function(*args, **kwargs)
    except kind:
        return
    assert False


data = b"ab\x00\xff"
encoded = zlib.compress(Payload(data), level=Level(1))
assert encoded.__class__ is bytes
assert zlib.decompress(Payload(encoded), wbits=0, bufsize=0) == data
mutable = bytearray(data)
raw = zlib.compress(mutable, True, -15)
mutable.clear()
mutable.extend(raw)
decoded = zlib.decompress(mutable, -15, 1)
mutable.clear()
assert decoded.__class__ is bytes and decoded == data
assert zlib.decompress(zlib.compress(b"")) == b""
assert zlib.decompress(encoded + b"junk") == data
assert zlib.decompress(encoded + encoded) == data
assert zlib.decompress(encoded, bufsize=2**40) == data
rejects(zlib.error, zlib.decompress, b"")
rejects(zlib.error, zlib.decompress, encoded[:-1])
rejects(zlib.error, zlib.decompress, b"bad")
rejects(zlib.error, zlib.decompress, encoded, -15)
rejects(zlib.error, zlib.decompress, encoded, 7)
rejects(zlib.error, zlib.compress, data, 10)
rejects(zlib.error, zlib.compress, data, -2)
rejects(zlib.error, zlib.compress, data, wbits=-8)
rejects(ValueError, zlib.decompress, encoded, bufsize=-1)
rejects(OverflowError, zlib.compress, data, 2**31)
rejects(OverflowError, zlib.decompress, encoded, -2**32)
rejects(OverflowError, zlib.decompress, encoded, 15, 2**63)
rejects(TypeError, zlib.compress, "bad", 2**32)
rejects(TypeError, zlib.compress, data, 1.0)
rejects(TypeError, zlib.compress, data=data)
rejects(TypeError, zlib.decompress, data=encoded)
rejects(TypeError, zlib.compress, data, 1, level=1)
rejects(TypeError, zlib.decompress, encoded, extra=1)
rejects(TypeError, zlib.compress)
rejects(TypeError, zlib.decompress, encoded, 15, 1, 1)
