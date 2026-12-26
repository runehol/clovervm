"""One-shot compression and decompression of zlib and raw DEFLATE data."""

from _zlib import compress as _compress, decompress as _decompress

MAX_WBITS = 15
DEF_BUF_SIZE = 16384
Z_DEFAULT_COMPRESSION = -1
Z_NO_COMPRESSION = 0
Z_BEST_SPEED = 1
Z_BEST_COMPRESSION = 9


class error(Exception):
    __module__ = "zlib"


def _check_data(data):
    if not (isinstance(data, bytes) or isinstance(data, bytearray)):
        raise TypeError("a bytes-like object is required")


def _integer(value):
    if not isinstance(value, int):
        raise TypeError("an integer is required")
    return int.__index__(value)


def _c_int(value):
    value = _integer(value)
    if value < -2147483648 or value > 2147483647:
        raise OverflowError("Python int too large to convert to C int")
    return value


def _result(result, operation):
    if isinstance(result, bytes):
        return result
    if result == -4:  # Z_MEM_ERROR
        raise MemoryError()
    if result == -2 and operation == "compressing":
        raise error("Bad compression level")
    message = "Error " + str(result) + " while " + operation + " data"
    if result == -5:
        message += ": incomplete or truncated stream"
    raise error(message)


def compress(data, /, level=Z_DEFAULT_COMPRESSION, wbits=MAX_WBITS):
    """Compress a bytes or bytearray payload into bytes."""
    _check_data(data)
    return _result(_compress(data, _c_int(level), _c_int(wbits)), "compressing")


def decompress(data, /, wbits=MAX_WBITS, bufsize=DEF_BUF_SIZE):
    """Decode the first complete stream, ignoring any trailing bytes."""
    _check_data(data)
    return _result(_decompress(data, _c_int(wbits), _integer(bufsize)), "decompressing")
