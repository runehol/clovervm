"""Sequential UTF-8 text streams for io."""

from _io import (
    IOBase, FileIO, BufferedReader, BufferedWriter, UnsupportedOperation,
    DEFAULT_BUFFER_SIZE, _decode_utf8_stream_chunk,
)
from builtins import __clover_runtime_type__ as _runtime_type


_CHUNK_SIZE = 8192

# Signed C argument bounds on CloverVM's 64-bit targets. Upper bounds are exclusive.
_C_INT_LIMIT = 1 << 31
_C_INT_MIN = -_C_INT_LIMIT
_SSIZE_LIMIT = 1 << 63
_SSIZE_MIN = -_SSIZE_LIMIT


def _read_count(size, minimum, limit):
    if not isinstance(size, int):
        size = __clover_call_special__(
            size, '__index__', TypeError, 'object cannot be interpreted as an integer'
        )
    size = int.__index__(size)
    if size < minimum or size >= limit:
        raise OverflowError('read size is out of range')
    return size


def _is_interrupted_write(error):
    try:
        code = error.errno
        if not isinstance(code, int):
            return False
        # Exact OSError construction maps the platform EINTR to InterruptedError.
        return isinstance(OSError(int.__index__(code), ''), InterruptedError)
    except BaseException:
        # Preserve the write error if retry cannot be determined.
        return False


def _check_open_string(value):
    if not str.isascii(value):
        str.encode(value, 'utf-8')
    if str.__contains__(value, '\x00'):
        raise ValueError('embedded null character')


def _open_string(value, argument):
    if value is None and argument != 'mode':
        return None
    if not isinstance(value, str):
        raise TypeError('invalid type for open() argument ' + argument)
    _check_open_string(value)
    return str.__str__(value)


def _open_mode(mode):
    seen = ''
    access = ''
    access_count = 0
    for index in range(len(mode)):
        flag = mode[index]
        if flag not in 'rwaxbt+' or flag in seen:
            raise ValueError('invalid mode: ' + repr(mode))
        if flag in 'rwax':
            access = flag
            access_count += 1
        seen += flag
    binary = 'b' in seen
    if binary and 't' in seen:
        raise ValueError("can't have text and binary mode at once")
    if access_count > 1:
        raise ValueError('must have exactly one of create/read/write/append mode')
    return access


def open(file, mode='r', buffering=-1, encoding=None, errors=None, newline=None,
         closefd=True, opener=None):
    """Open a POSIX path for one-way binary or UTF-8 text I/O."""
    mode = _open_string(mode, 'mode')
    if not isinstance(buffering, int):
        buffering = __clover_call_special__(
            buffering, '__index__', TypeError, 'object cannot be interpreted as an integer'
        )
    buffering = int.__index__(buffering)
    if buffering < _C_INT_MIN or buffering >= _C_INT_LIMIT:
        raise OverflowError('buffering is outside the C int range')
    encoding = _open_string(encoding, 'encoding')
    errors = _open_string(errors, 'errors')
    newline = _open_string(newline, 'newline')
    closefd = bool(closefd)
    if not isinstance(file, str):
        file = __clover_call_special__(
            file, '__fspath__', TypeError, 'open() requires a string path or path-like object'
        )
        if not isinstance(file, str):
            raise TypeError('__fspath__ must return a string for open()')

    access = _open_mode(mode)
    binary = 'b' in mode
    if binary:
        for option in (('encoding', encoding), ('errors', errors), ('newline', newline)):
            if option[1] is not None:
                raise ValueError('binary mode does not accept the ' + option[0] + ' argument')
        if buffering == 1:
            raise ValueError('line buffering is unsupported in binary mode')
    if not access:
        raise ValueError('must have exactly one of create/read/write/append mode')
    if '+' in mode:
        raise NotImplementedError('open() does not support update modes')
    if opener is not None:
        raise NotImplementedError('open() does not support custom openers')

    # FileIO's native encoder accepts surrogate code points. Reject them here
    # so an unsupported filesystem spelling cannot reach the OS.
    _check_open_string(file)
    raw = FileIO(file, access, closefd)
    stream = raw
    try:
        if buffering == 0:
            if not binary:
                raise ValueError("can't have unbuffered text I/O")
            return raw

        line_buffering = not binary and (buffering == 1 or (buffering < 0 and raw.isatty()))
        size = DEFAULT_BUFFER_SIZE if buffering <= 1 else buffering
        if access == 'r':
            stream = BufferedReader(raw, size)
        else:
            stream = BufferedWriter(raw, size)
        if not binary:
            stream = TextIOWrapper(stream, encoding, errors, newline, line_buffering)
            stream.mode = mode
        return stream
    except BaseException:
        try:
            stream.close()
        except BaseException:
            # Keep the exception that prevented the stream from being returned.
            pass
        raise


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
        _read_count(size, _C_INT_MIN, _C_INT_LIMIT)
        raise UnsupportedOperation('read')

    def readline(self, size=-1, /):
        _read_count(size, _C_INT_MIN, _C_INT_LIMIT)
        raise UnsupportedOperation('readline')

    def readlines(self, hint=-1, /):
        if not isinstance(self, IOBase):
            raise TypeError('readlines() requires an IOBase instance')
        remaining = -1 if hint is None else _read_count(hint, _SSIZE_MIN, _SSIZE_LIMIT)
        if remaining <= 0:
            return list(self)

        lines = []
        for line in self:
            lines.append(line)
            remaining -= len(line)
            if remaining < 0:
                break
        return lines

    def write(self, s, /):
        if not isinstance(s, str):
            raise TypeError('write() argument must be str')
        raise UnsupportedOperation('write')

    def writelines(self, lines, /):
        IOBase._checkClosed(self)
        for line in lines:
            while True:
                try:
                    self.write(line)
                except OSError as error:
                    if not _is_interrupted_write(error):
                        raise
                else:
                    break

    def detach(self, /):
        raise UnsupportedOperation('detach')


class TextIOWrapper(TextIOBase):
    __module__ = 'io'
    _buffer = None

    def __init__(self, buffer, encoding=None, errors=None, newline=None,
                 line_buffering=False, write_through=False):
        if self._buffer is not None:
            raise ValueError('TextIOWrapper is already initialized')
        if encoding is not None:
            if not isinstance(encoding, str):
                raise TypeError('encoding must be str or None')
        if errors is not None:
            if not isinstance(errors, str):
                raise TypeError('errors must be str or None')
        if newline is not None:
            if not isinstance(newline, str):
                raise TypeError('newline must be str or None')
            # Store a base str so later operations cannot dispatch to overrides.
            newline = str.__str__(newline)
            if newline not in ('', '\n', '\r', '\r\n'):
                raise ValueError('illegal newline value')
        if encoding is not None and not str.__eq__(encoding, 'utf-8'):
            raise LookupError('TextIOWrapper supports only utf-8')
        if errors is not None and not str.__eq__(errors, 'strict'):
            raise LookupError('TextIOWrapper supports only strict errors')
        line_buffering = bool(line_buffering)
        write_through = bool(write_through)

        buffer_type = _runtime_type(buffer)
        if buffer_type is not BufferedReader and buffer_type is not BufferedWriter:
            raise TypeError('TextIOWrapper requires a BufferedReader or BufferedWriter')
        if buffer.raw is None or buffer.closed:
            raise ValueError('TextIOWrapper requires an open, attached buffer')
        if _runtime_type(buffer.raw) is not FileIO:
            raise TypeError('TextIOWrapper requires a FileIO raw stream')

        # Flag conversion can run Python code and initialize this instance.
        if self._buffer is not None:
            raise ValueError('TextIOWrapper is already initialized')
        self._reading = buffer_type is BufferedReader
        self._newline = newline
        self._line_buffering = line_buffering
        self._write_through = write_through
        self._decoded = ''
        self._pos = 0
        self._utf8_tail = b''
        self._pending_cr = False
        self._seen_cr = False
        self._seen_lf = False
        self._seen_crlf = False
        self._pending_write = bytearray()
        self._buffer = buffer

    @property
    def buffer(self):
        return self._buffer

    @property
    def name(self):
        return self._buffer.name

    @property
    def closed(self):
        return self._buffer is None or self._buffer.closed

    @property
    def encoding(self):
        return 'utf-8'

    @property
    def errors(self):
        return 'strict'

    @property
    def line_buffering(self):
        return self._line_buffering

    @property
    def write_through(self):
        return self._write_through

    @property
    def newlines(self):
        endings = []
        if self._seen_cr:
            endings.append('\r')
        if self._seen_lf:
            endings.append('\n')
        if self._seen_crlf:
            endings.append('\r\n')
        if not endings:
            return None
        if len(endings) == 1:
            return endings[0]
        return tuple(endings)

    def _check_open(self):
        if self.closed:
            raise ValueError('I/O operation on closed file.')

    def readable(self, /):
        self._check_open()
        return self._reading

    def writable(self, /):
        self._check_open()
        return not self._reading

    def seekable(self, /):
        self._check_open()
        return False

    def fileno(self, /):
        self._check_open()
        return self._buffer.fileno()

    def isatty(self, /):
        self._check_open()
        return self._buffer.isatty()

    def _decode(self, data, final):
        if self._utf8_tail:
            data = self._utf8_tail + data
        decoded = _decode_utf8_stream_chunk(data, final)
        text = decoded[0]
        consumed = decoded[1]
        self._utf8_tail = data[consumed:] if consumed != len(data) else b''

        newline = self._newline
        if newline is not None and newline != '':
            return text
        if self._pending_cr:
            text = '\r' + text
        self._pending_cr = not final and bool(text) and text[-1] == '\r'
        if self._pending_cr:
            text = text[:-1]

        pairs = text.count('\r\n')
        self._seen_crlf = self._seen_crlf or pairs != 0
        self._seen_cr = self._seen_cr or text.count('\r') > pairs
        self._seen_lf = self._seen_lf or text.count('\n') > pairs
        if newline is None and (pairs or text.find('\r') >= 0):
            text = text.replace('\r\n', '\n').replace('\r', '\n')
        return text

    def _line_end(self, text, end):
        newline = self._newline
        if newline == '':
            # A missing terminator stays cached until the next refill.
            if self._next_cr < self._pos:
                cr = text.find('\r', self._pos)
                self._next_cr = len(text) if cr < 0 else cr
            if self._next_lf < self._pos:
                lf = text.find('\n', self._pos)
                self._next_lf = len(text) if lf < 0 else lf
            cr = self._next_cr
            lf = self._next_lf
            if cr < end and cr < lf:
                return cr + 2 if lf == cr + 1 and lf < end else cr + 1
            return lf + 1 if lf < end else -1
        if newline is None:
            newline = '\n'
        found = text.find(newline, self._pos, end)
        return found + len(newline) if found >= 0 else -1

    def _read_chunks(self, size, line):
        self._check_open()
        if not self._reading:
            raise UnsupportedOperation('not readable')
        if size == 0:
            return ''
        if size < 0 and not line:
            data = self._buffer.read()
            if data is None:
                raise BlockingIOError('binary stream would block')
            tail = self._decode(data, True)
            prefix = self._decoded[self._pos:]
            self._decoded = ''
            self._pos = 0
            if not prefix:
                return tail
            if not tail:
                return prefix
            return prefix + tail

        parts = []
        eof = False
        fixed_crlf = line and self._newline == '\r\n'
        split_crlf = False
        while size != 0 or split_crlf:
            if self._pos == len(self._decoded):
                if eof:
                    break
                data = self._buffer.read1(_CHUNK_SIZE)
                eof = not data
                self._decoded = self._decode(data, eof)
                self._pos = 0
                self._next_cr = -1
                self._next_lf = -1
                if not self._decoded:
                    continue
            if size == 0:
                break
            end = len(self._decoded)
            if size >= 0:
                end = self._pos + min(size, end - self._pos)
            if split_crlf and self._decoded[self._pos] == '\n':
                line_end = self._pos + 1
            else:
                line_end = self._line_end(self._decoded, end) if line else -1
            if line_end >= 0:
                end = line_end
            parts.append(self._decoded[self._pos:end])
            if size > 0:
                size -= end - self._pos
            self._pos = end
            if line_end >= 0:
                break
            # Only a current readline can use a CR already returned by the scan.
            # Look ahead even when its size limit leaves the possible LF unread.
            split_crlf = (
                fixed_crlf and end == len(self._decoded) and self._decoded[end - 1] == '\r'
            )
        return ''.join(parts)

    def read(self, size=-1, /):
        size = -1 if size is None else _read_count(size, _SSIZE_MIN, _SSIZE_LIMIT)
        return self._read_chunks(size, False)

    def readline(self, size=-1, /):
        return self._read_chunks(_read_count(size, _SSIZE_MIN, _SSIZE_LIMIT), True)

    def __next__(self, /):
        if _runtime_type(self) is TextIOWrapper:
            line = TextIOWrapper._read_chunks(self, -1, True)
        else:
            if not isinstance(self, TextIOWrapper):
                raise TypeError('TextIOWrapper method requires a TextIOWrapper instance')
            if self._buffer is None:
                raise ValueError('I/O operation on uninitialized object')
            line = self.readline()
            if not isinstance(line, str):
                raise OSError(
                    "readline() should have returned a str object, not '" +
                    _runtime_type(line).__name__ + "'"
                )
        if str.__len__(line) == 0:
            raise StopIteration
        return line

    def _drain(self):
        if self._pending_write:
            data = bytes(self._pending_write)
            # On failure the binary writer can already have accepted a prefix.
            self._pending_write.clear()
            self._buffer.write(data)

    def write(self, text, /):
        if not isinstance(text, str):
            raise TypeError('write() argument must be str')
        self._check_open()
        if self._reading:
            raise UnsupportedOperation('not writable')
        count = str.__len__(text)
        newline = self._newline
        line_flush = self._line_buffering and (
            str.find(text, '\n') >= 0 or str.find(text, '\r') >= 0
        )
        if newline == '\r' or newline == '\r\n':
            text = str.replace(text, '\n', newline)
        data = str.encode(text, 'utf-8')
        if len(data) >= _CHUNK_SIZE or self._write_through:
            self._drain()
            if data:
                self._buffer.write(data)
        else:
            self._pending_write.extend(data)
            if len(self._pending_write) >= _CHUNK_SIZE or line_flush:
                self._drain()
        if line_flush:
            self._buffer.flush()
        return count

    def flush(self, /):
        self._check_open()
        self._drain()
        return self._buffer.flush()

    def close(self, /):
        if self._buffer is None:
            return
        try:
            if not self.closed:
                try:
                    self.flush()
                finally:
                    self._buffer.close()
        finally:
            self._decoded = ''
            self._pos = 0
            self._utf8_tail = b''
            self._pending_cr = False
            self._pending_write.clear()
