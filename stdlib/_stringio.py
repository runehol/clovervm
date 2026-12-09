"""Managed in-memory text streams."""

from _textio import TextIOBase, _C_INT_LIMIT, _C_INT_MIN, _SSIZE_LIMIT, _SSIZE_MIN


_BLOCK_SIZE = 1024
# String lengths use CloverVM's signed tagged integers on 64-bit targets.
_MAX_CONTENT_SIZE = 2**58 - 1

# String repetition is unavailable. Build one reusable block of padding.
_NUL_BLOCK = "\0"
while str.__len__(_NUL_BLOCK) < _BLOCK_SIZE:
    _NUL_BLOCK += _NUL_BLOCK


def _index(value):
    if not isinstance(value, int):
        value = __clover_call_special__(
            value, "__index__", TypeError, "object cannot be interpreted as an integer"
        )
        if not isinstance(value, int):
            raise TypeError("__index__ returned non-int")
    return int.__index__(value)


def _read_size(size):
    if size is None:
        return -1
    size = _index(size)
    if size < _SSIZE_MIN or size >= _SSIZE_LIMIT:
        raise OverflowError("cannot fit int into an index-sized integer")
    return size


def _require_receiver(stream):
    if not isinstance(stream, StringIO):
        raise TypeError("StringIO method requires a StringIO instance")


class StringIO(TextIOBase):
    """A seekable text stream stored in memory."""

    def __init__(self, /, initial_value=""):
        if initial_value is not None and not isinstance(initial_value, str):
            raise TypeError("initial_value must be str or None")
        self._blocks = {}
        self._size = 0
        self._pos = 0
        if initial_value is not None and str.__len__(initial_value):
            StringIO._write_text(self, initial_value)
            self._pos = 0

    def _require_open(self):
        if self._blocks is None:
            raise ValueError("I/O operation on closed file")

    @property
    def closed(self):
        return self._blocks is None

    @property
    def newlines(self):
        StringIO._require_open(self)
        return None

    def close(self, /):
        _require_receiver(self)
        self._blocks = None

    def flush(self, /):
        _require_receiver(self)

    def readable(self, /):
        StringIO._require_open(self)
        return True

    def writable(self, /):
        StringIO._require_open(self)
        return True

    def seekable(self, /):
        StringIO._require_open(self)
        return True

    def tell(self, /):
        StringIO._require_open(self)
        return self._pos

    def seek(self, pos, whence=0, /):
        pos = _index(pos)
        if pos < _SSIZE_MIN or pos >= _SSIZE_LIMIT:
            raise OverflowError("Python int too large to convert to C ssize_t")
        whence = _index(whence)
        if whence < _C_INT_MIN or whence >= _C_INT_LIMIT:
            raise OverflowError("Python int too large to convert to C int")
        StringIO._require_open(self)
        if whence == 0:
            if pos < 0:
                raise ValueError("Negative seek position " + str(pos))
        elif whence == 1 or whence == 2:
            if pos != 0:
                raise OSError("Can't do nonzero cur-relative seeks")
            pos = self._pos if whence == 1 else self._size
        else:
            raise ValueError("Invalid whence (" + str(whence) + ", should be 0, 1 or 2)")
        self._pos = pos
        return pos

    def write(self, s, /):
        if not isinstance(s, str):
            raise TypeError("string argument expected")
        StringIO._require_open(self)
        size = str.__len__(s)
        if size:
            StringIO._write_text(self, s)
        return size

    def _write_text(self, text):
        size = str.__len__(text)
        pos = self._pos
        end = pos + size
        if end >= _SSIZE_LIMIT:
            raise OverflowError("new position too large")
        if end > _MAX_CONTENT_SIZE:
            raise OverflowError("StringIO contents exceed the VM string size limit")

        # Blocks store the written prefix. A missing block or unwritten suffix
        # reads as NUL within the logical size. Only touched blocks are stored.
        blocks = self._blocks
        start = 0
        while start < size:
            index = pos // _BLOCK_SIZE
            offset = pos % _BLOCK_SIZE
            count = size - start
            if count > _BLOCK_SIZE - offset:
                count = _BLOCK_SIZE - offset
            piece = str.__getitem__(text, slice(start, start + count))
            if count != _BLOCK_SIZE:
                old = blocks.get(index, "")
                old_size = str.__len__(old)
                if offset:
                    prefix = old
                    if offset < old_size:
                        prefix = old[:offset]
                    elif offset > old_size:
                        prefix += _NUL_BLOCK[:offset - old_size]
                    piece = prefix + piece
                if offset + count < old_size:
                    piece += old[offset + count:]
            blocks[index] = piece
            pos += count
            start += count
        self._pos = end
        if end > self._size:
            self._size = end

    def _read_range(self, start, end):
        blocks = self._blocks
        pieces = []
        while start < end:
            offset = start % _BLOCK_SIZE
            count = end - start
            if count > _BLOCK_SIZE - offset:
                count = _BLOCK_SIZE - offset
            block = blocks.get(start // _BLOCK_SIZE, "")
            if offset == 0 and str.__len__(block) == count:
                piece = block
            elif not block and count == _BLOCK_SIZE:
                piece = _NUL_BLOCK
            else:
                piece = block[offset:offset + count]
                piece_size = str.__len__(piece)
                if piece_size < count:
                    piece += _NUL_BLOCK[:count - piece_size]
            pieces.append(piece)
            start += count
        return "".join(pieces)

    def _line_end(self, start, end):
        blocks = self._blocks
        while start < end:
            index = start // _BLOCK_SIZE
            offset = start % _BLOCK_SIZE
            stop = offset + (end - start)
            if stop > _BLOCK_SIZE:
                stop = _BLOCK_SIZE
            block = blocks.get(index, "")
            found = block.find("\n", offset, stop)
            if found != -1:
                return start + found - offset + 1
            start += stop - offset
        return end

    def _read(self, size, line):
        size = _read_size(size)
        StringIO._require_open(self)
        start = self._pos
        end = self._size
        if 0 <= size < end - start:
            end = start + size
        if end <= start:
            return ""
        if line:
            end = StringIO._line_end(self, start, end)
        result = StringIO._read_range(self, start, end)
        self._pos = end
        return result

    def read(self, size=-1, /):
        return StringIO._read(self, size, False)

    def readline(self, size=-1, /):
        return StringIO._read(self, size, True)

    def getvalue(self, /):
        StringIO._require_open(self)
        return StringIO._read_range(self, 0, self._size)
