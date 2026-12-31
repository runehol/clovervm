"""Managed in-memory text streams."""

from _textio import TextIOBase, _C_INT_LIMIT, _C_INT_MIN, _SSIZE_LIMIT, _SSIZE_MIN
from builtins import __clover_runtime_type__ as _runtime_type
from sys import maxsize as _STR_MAX


_BLOCK_SIZE = 1024
_NEWLINE_KINDS = ("\r", "\n", "\r\n")
_UNINITIALIZED = object()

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


def _newline_mode(newline):
    if newline is None:
        return None
    if not isinstance(newline, str):
        raise TypeError("newline must be str or None")
    # CPython's newline argument is interpreted as a NUL-terminated string.
    nul = str.find(newline, "\0")
    end = str.__len__(newline) if nul == -1 else nul
    mode = str.__getitem__(newline, slice(0, end))
    valid_mode = mode in ("", "\n", "\r", "\r\n")
    if nul != -1 or not valid_mode:
        # CPython validates the full string before interpreting its C-string
        # prefix, so a lone surrogate after a NUL also raises.
        str.encode(newline, "utf-8")
    if not valid_mode:
        raise ValueError("illegal newline value: " + repr(newline))
    return mode


def _require_receiver(stream):
    if not isinstance(stream, StringIO):
        raise TypeError("StringIO method requires a StringIO instance")


class StringIO(TextIOBase):
    """A seekable text stream stored in memory."""

    _blocks = _UNINITIALIZED

    def __init__(self, /, initial_value="", newline="\n"):
        mode = _newline_mode(newline)
        if initial_value is not None and not isinstance(initial_value, str):
            raise TypeError("initial_value must be str or None")
        self._blocks = {}
        self._size = 0
        self._pos = 0
        self._newline = mode
        self._seen_newlines = 0
        if initial_value is not None and str.__len__(initial_value):
            StringIO._write_text(self, initial_value)
            self._pos = 0

    def _require_open(self):
        blocks = self._blocks
        if blocks is None:
            raise ValueError("I/O operation on closed file")
        if blocks is _UNINITIALIZED:
            raise ValueError("I/O operation on uninitialized object")

    @property
    def closed(self):
        blocks = self._blocks
        if blocks is _UNINITIALIZED:
            raise ValueError("I/O operation on uninitialized object")
        return blocks is None

    @property
    def newlines(self):
        StringIO._require_open(self)
        seen = self._seen_newlines
        kinds = []
        for i in range(3):
            if seen & (1 << i):
                kinds.append(_NEWLINE_KINDS[i])
        if not kinds:
            return None
        if list.__len__(kinds) == 1:
            return kinds[0]
        return tuple(kinds)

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

    def truncate(self, pos=None, /):
        _require_receiver(self)
        if pos is not None:
            pos = _read_size(pos)
        StringIO._require_open(self)
        if pos is None:
            pos = self._pos
        if pos < 0:
            raise ValueError("Negative size value " + str(pos))
        if pos >= self._size:
            return pos

        blocks = self._blocks
        boundary = pos // _BLOCK_SIZE
        offset = pos % _BLOCK_SIZE
        first_discarded = boundary + 1 if offset else boundary
        discarded = []
        for index in blocks:
            if index >= first_discarded:
                discarded.append(index)
        if offset:
            block = blocks.get(boundary, "")
            if str.__len__(block) > offset:
                blocks[boundary] = block[:offset]
        for index in discarded:
            del blocks[index]
        self._size = pos
        return pos

    def _write_text(self, text):
        mode = self._newline
        seen = self._seen_newlines
        if mode is None or mode == "":
            # CRLF pairs are counted within each input, including the initial
            # value. A CR and LF written separately count as separate endings.
            pairs = str.count(text, "\r\n")
            if pairs:
                seen |= 4
            if str.count(text, "\r") > pairs:
                seen |= 1
            if str.count(text, "\n") > pairs:
                seen |= 2
            # The decoder records endings before the write checks its end
            # position. Overflow leaves the content and cursor intact.
            self._seen_newlines = seen
            if mode is None:
                text = str.replace(str.replace(text, "\r\n", "\n"), "\r", "\n")
        elif mode == "\r" or mode == "\r\n":
            text = str.replace(text, "\n", mode)

        size = str.__len__(text)
        pos = self._pos
        end = pos + size
        if end >= _SSIZE_LIMIT:
            raise OverflowError("new position too large")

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
        # CloverVM currently reports its string storage limit in sys.maxsize.
        if end - start > _STR_MAX:
            raise OverflowError("StringIO result exceeds the VM string size limit")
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
        mode = self._newline
        universal = mode == ""
        delimiter = "\n" if mode is None or universal else mode
        blocks = self._blocks
        first = start // _BLOCK_SIZE
        last = (end - 1) // _BLOCK_SIZE
        if end - start > _STR_MAX:
            # A short line can precede a huge hole. Only stored blocks can
            # contain a newline, and writes can create them in any order.
            indices = []
            for index in blocks:
                if first <= index <= last:
                    indices.append(index)
            indices.sort()
        else:
            indices = range(first, last + 1)
        for index in indices:
            block_start = index * _BLOCK_SIZE
            offset = start - block_start if index == first else 0
            stop = end - block_start if index == last else _BLOCK_SIZE
            block = blocks.get(index, "")
            found = block.find(delimiter, offset, stop)
            if universal:
                cr = block.find("\r", offset, stop)
                if cr != -1 and (found == -1 or cr < found):
                    after_cr = block_start + cr + 1
                    if after_cr < end:
                        next_block = blocks.get(after_cr // _BLOCK_SIZE, "")
                        next_offset = after_cr % _BLOCK_SIZE
                        if next_block[next_offset:next_offset + 1] == "\n":
                            return after_cr + 1
                    return after_cr
            if found != -1:
                return block_start + found + str.__len__(delimiter)

            # An explicit CRLF delimiter can straddle two blocks. A CR at
            # the size limit is returned as data without consuming the LF.
            next_start = block_start + stop
            if (delimiter == "\r\n" and next_start < end and
                    str.__len__(block) == _BLOCK_SIZE and block[-1] == "\r" and
                    blocks.get(index + 1, "")[:1] == "\n"):
                return next_start + 1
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

    def __next__(self, /):
        if _runtime_type(self) is StringIO:
            line = StringIO._read(self, -1, True)
        else:
            _require_receiver(self)
            StringIO._require_open(self)
            line = self.readline()
            if not isinstance(line, str):
                raise OSError(
                    "readline() should have returned a str object, not '" +
                    _runtime_type(line).__name__ + "'"
                )
        if str.__len__(line) == 0:
            raise StopIteration
        return line

    def getvalue(self, /):
        StringIO._require_open(self)
        return StringIO._read_range(self, 0, self._size)
