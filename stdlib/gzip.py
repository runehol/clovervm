"""One-shot compression and decompression of gzip members."""

from _zlib import _compress_gzip, _inflate_raw_at
from binascii import crc32 as _crc32
from struct import Struct as _Struct
import time as _time
import zlib

__all__ = ["BadGzipFile", "compress", "decompress"]

_TRAILER = _Struct("<II")
_UINT32_LIMIT = 2**32
_UINT16_MASK = 65535
_FHCRC = 2
_FEXTRA = 4
_FNAME = 8
_FCOMMENT = 16
_Z_BUF_ERROR = -5
_ZERO_BLOCK = bytes(1024)
_ZERO_BLOCK_SIZE = len(_ZERO_BLOCK)


class BadGzipFile(OSError):
    __module__ = "gzip"


def compress(data, compresslevel=6, *, mtime=0):
    """Compress data into one gzip member with a reproducible timestamp by default."""
    zlib._check_data(data)
    compressed = zlib._result(
        _compress_gzip(data, zlib._c_int(compresslevel)), "compressing"
    )
    if mtime is None:
        mtime = _time.time()
    if not 0 <= mtime < _UINT32_LIMIT:
        mtime = 0
    return b"".join((compressed[:4], int(mtime).to_bytes(4, "little"),
                     compressed[8:9], b"\xff", compressed[10:]))


def _unexpected_eof():
    return EOFError("Compressed file ended before the end-of-stream marker was reached")


def _skip_string(data, container, offset):
    end = container.find(data, b"\x00", offset)
    if end < 0:
        raise _unexpected_eof()
    return end + 1


def _header_end(data, container, start, size):
    get = container.__getitem__
    magic = get(data, slice(start, start + 2))
    if magic != b"\x1f\x8b":
        raise BadGzipFile("Not a gzipped file (" + repr(bytes(magic)) + ")")
    offset = start + 10
    if offset > size:
        raise _unexpected_eof()
    if get(data, start + 2) != 8:
        raise BadGzipFile("Unknown compression method")
    flags = get(data, start + 3)
    if flags & _FEXTRA:
        if size - offset < 2:
            raise _unexpected_eof()
        extra_size = int.from_bytes(get(data, slice(offset, offset + 2)), "little")
        offset += 2 + extra_size
        if offset > size:
            raise _unexpected_eof()
    if flags & _FNAME:
        offset = _skip_string(data, container, offset)
    if flags & _FCOMMENT:
        offset = _skip_string(data, container, offset)
    if flags & _FHCRC:
        if size - offset < 2:
            raise _unexpected_eof()
        expected_crc = int.from_bytes(get(data, slice(offset, offset + 2)), "little")
        header_crc = _crc32(get(data, slice(start, offset))) & _UINT16_MASK
        if expected_crc != header_crc:
            actual = header_crc.to_bytes(2, "big").hex()
            expected = expected_crc.to_bytes(2, "big").hex()
            raise BadGzipFile("Corrupted gzip header. Checksums do not match: "
                              + actual + " != " + expected)
        offset += 2
    return offset


def decompress(data):
    """Decompress and validate all gzip members in data."""
    zlib._check_data(data)
    container = bytes if isinstance(data, bytes) else bytearray
    size = container.__len__(data)
    get = container.__getitem__
    startswith = container.startswith
    offset = 0
    members = []
    while offset < size:
        start = _header_end(data, container, offset, size)
        result = _inflate_raw_at(data, start)
        if not isinstance(result, tuple):
            if result == _Z_BUF_ERROR:
                raise _unexpected_eof()
            zlib._result(result, "decompressing")
        member = result[0]
        trailer = result[1]
        if size - trailer < _TRAILER.size:
            raise _unexpected_eof()
        checks = _TRAILER.unpack_from(data, trailer)
        if checks[0] != _crc32(member):
            raise BadGzipFile("CRC check failed")
        member_size = len(member)
        if checks[1] != member_size % _UINT32_LIMIT:
            raise BadGzipFile("Incorrect length of data produced")
        if member_size:
            members.append(member)

        offset = trailer + _TRAILER.size
        if offset < size and get(data, offset) == 0:
            # Compare blocks in place, then scan the remaining partial block.
            while startswith(data, _ZERO_BLOCK, offset):
                offset += _ZERO_BLOCK_SIZE
            while offset < size and get(data, offset) == 0:
                offset += 1
    return b"".join(members)
