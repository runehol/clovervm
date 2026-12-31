"""Managed in-memory binary streams."""

from _io import BufferedIOBase
from _stringio import _index, _read_size
from _textio import _C_INT_LIMIT, _C_INT_MIN, _SSIZE_LIMIT, _SSIZE_MIN
from builtins import __clover_runtime_type__ as _runtime_type
from sys import maxsize as _BYTES_MAX


_BLOCK_SIZE = 1024
_NUL_BLOCK = bytes(_BLOCK_SIZE)
_EMPTY = ()


def _input_size(data):
    if isinstance(data, bytes):
        return bytes.__len__(data)
    if isinstance(data, bytearray):
        return bytearray.__len__(data)
    raise TypeError("a bytes-like object is required")


def _require_receiver(stream):
    if not isinstance(stream, BytesIO):
        raise TypeError("BytesIO method requires a BytesIO instance")


class BytesIO(BufferedIOBase):
    """A seekable binary stream stored in memory."""

    __module__ = "io"

    # Before initialization the stream is open and empty. Allocate a private
    # block dictionary on the first nonempty write.
    _blocks = _EMPTY
    _size = 0
    _pos = 0

    def __init__(self, /, initial_bytes=None):
        _require_receiver(self)
        # Only exact bytes can reopen a closed stream. Other binary input
        # follows write()'s closed-state check.
        if self._blocks is not None or _runtime_type(initial_bytes) is bytes:
            self._blocks = _EMPTY
        self._size = 0
        self._pos = 0
        if initial_bytes is not None:
            BytesIO.write(self, initial_bytes)
            self._pos = 0

    @property
    def closed(self):
        return self._blocks is None

    def _require_open(self):
        _require_receiver(self)
        if self._blocks is None:
            raise ValueError("I/O operation on closed file.")

    def close(self, /):
        _require_receiver(self)
        self._blocks = None

    def flush(self, /):
        BytesIO._require_open(self)

    def readable(self, /):
        BytesIO._require_open(self)
        return True

    def writable(self, /):
        BytesIO._require_open(self)
        return True

    def seekable(self, /):
        BytesIO._require_open(self)
        return True

    def tell(self, /):
        BytesIO._require_open(self)
        return self._pos

    def seek(self, pos, whence=0, /):
        _require_receiver(self)
        pos = _index(pos)
        if pos < _SSIZE_MIN or pos >= _SSIZE_LIMIT:
            raise OverflowError("Python int too large to convert to C ssize_t")
        whence = _index(whence)
        if whence < _C_INT_MIN or whence >= _C_INT_LIMIT:
            raise OverflowError("Python int too large to convert to C int")
        BytesIO._require_open(self)
        if whence == 0:
            if pos < 0:
                raise ValueError("negative seek value " + str(pos))
        elif whence == 1:
            pos += self._pos
        elif whence == 2:
            pos += self._size
        else:
            raise ValueError("invalid whence (" + str(whence) + ", should be 0, 1 or 2)")
        if pos >= _SSIZE_LIMIT:
            raise OverflowError("new position too large")
        if pos < 0:
            pos = 0
        self._pos = pos
        return pos

    def truncate(self, size=None, /):
        BytesIO._require_open(self)
        if size is None:
            size = self._pos
        else:
            size = _read_size(size)
            if size < 0:
                raise ValueError("negative size value " + str(size))
            # __index__ may have closed or otherwise changed the stream.
            BytesIO._require_open(self)
        if size >= self._size:
            return size
        if size == 0:
            self._blocks = _EMPTY
            self._size = 0
            return 0

        blocks = self._blocks
        boundary = size // _BLOCK_SIZE
        offset = size % _BLOCK_SIZE
        first_discarded = boundary + 1 if offset else boundary
        discarded = []
        for index in blocks:
            if index >= first_discarded:
                discarded.append(index)
        if offset:
            block = blocks.get(boundary, b"")
            if bytes.__len__(block) > offset:
                blocks[boundary] = block[:offset]
        for index in discarded:
            del blocks[index]
        self._size = size
        return size

    def write(self, b, /):
        _require_receiver(self)
        size = _input_size(b)
        BytesIO._require_open(self)
        if size == 0:
            return 0

        pos = self._pos
        end = pos + size
        if end >= _SSIZE_LIMIT:
            raise OverflowError("new buffer size too large")

        blocks = self._blocks
        if blocks is _EMPTY:
            blocks = {}
            self._blocks = blocks
        exact_bytes = _runtime_type(b) is bytes
        if isinstance(b, bytes):
            get_slice = bytes.__getitem__
        else:
            get_slice = bytearray.__getitem__
        start = 0
        while start < size:
            index = pos // _BLOCK_SIZE
            offset = pos % _BLOCK_SIZE
            count = size - start
            if count > _BLOCK_SIZE - offset:
                count = _BLOCK_SIZE - offset
            if exact_bytes and count == size:
                piece = b
            else:
                piece = bytes(get_slice(b, slice(start, start + count)))

            # Missing blocks and unwritten suffixes represent zeroes.
            if count != _BLOCK_SIZE:
                old = blocks.get(index, b"")
                old_size = bytes.__len__(old)
                prefix = old[:offset] if offset else b""
                padding = _NUL_BLOCK[:offset - old_size] if offset > old_size else b""
                suffix = old[offset + count:] if offset + count < old_size else b""
                if prefix or padding or suffix:
                    piece = b"".join((prefix, padding, piece, suffix))
            blocks[index] = piece
            pos += count
            start += count
        self._pos = end
        if end > self._size:
            self._size = end
        return size

    def _read_range(self, start, end):
        # CloverVM currently reports its bytes storage limit in sys.maxsize.
        if end - start > _BYTES_MAX:
            raise OverflowError("BytesIO result exceeds the VM bytes size limit")
        blocks = self._blocks
        pieces = []
        while start < end:
            offset = start % _BLOCK_SIZE
            count = end - start
            if count > _BLOCK_SIZE - offset:
                count = _BLOCK_SIZE - offset
            block = blocks.get(start // _BLOCK_SIZE, b"")
            block_size = bytes.__len__(block)
            if offset == 0 and block_size == count:
                pieces.append(block)
            else:
                available = block_size - offset
                if available > count:
                    available = count
                missing = count
                if available > 0:
                    pieces.append(block[offset:offset + available])
                    missing -= available
                if missing == _BLOCK_SIZE:
                    pieces.append(_NUL_BLOCK)
                elif missing:
                    pieces.append(_NUL_BLOCK[:missing])
            start += count
        return b"".join(pieces)

    def read(self, size=-1, /):
        _require_receiver(self)
        size = _read_size(size)
        BytesIO._require_open(self)
        start = self._pos
        end = self._size
        if 0 <= size < end - start:
            end = start + size
        if end <= start:
            return b""
        result = BytesIO._read_range(self, start, end)
        self._pos = end
        return result

    def read1(self, size=-1, /):
        return BytesIO.read(self, size)

    def getvalue(self, /):
        BytesIO._require_open(self)
        if self._size == 0:
            return b""
        return BytesIO._read_range(self, 0, self._size)
