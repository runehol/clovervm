"""Shared base for text streams."""

from _io import IOBase, UnsupportedOperation


def _read_count(size, limit):
    if not isinstance(size, int):
        size = __clover_call_special__(
            size, '__index__', TypeError, 'object cannot be interpreted as an integer'
        )
    size = int.__index__(size)
    if size < -limit or size >= limit:
        raise OverflowError('read size is out of range')
    return size


class TextIOBase(IOBase):
    __module__ = 'io'

    @property
    def encoding(self):
        return None

    @property
    def errors(self):
        return None

    @property
    def newlines(self):
        return None

    def read(self, size=-1, /):
        _read_count(size, 1 << 31)
        raise UnsupportedOperation('read')

    def readline(self, size=-1, /):
        _read_count(size, 1 << 31)
        raise UnsupportedOperation('readline')

    def write(self, s, /):
        if not isinstance(s, str):
            raise TypeError('write() argument must be str')
        raise UnsupportedOperation('write')

    def detach(self, /):
        raise UnsupportedOperation('detach')
