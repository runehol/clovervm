import io
import os


class LineLimit:
    def __index__(self):
        return 2


def read_fixture(path, newline=None):
    return io.TextIOWrapper(
        io.BufferedReader(io.FileIO(path, 'rb')), encoding='utf-8', newline=newline
    )


def repeated(text, count):
    parts = []
    for i in range(count):
        parts.append(text)
    return ''.join(parts)


def check_reading(path):
    base = io.TextIOBase()
    assert isinstance(base, io.IOBase)
    assert base.encoding is None and base.errors is None and base.newlines is None
    try:
        base.read()
        assert False
    except io.UnsupportedOperation:
        pass

    data = '\u20ac\U0001f600\r\nx\ry\nz\r'
    with io.FileIO(path, 'wb') as raw:
        raw.write(data.encode())
    expected = (
        (None, ['\n', 'x\n', 'y\n', 'z\n']),
        ('', ['\r\n', 'x\r', 'y\n', 'z\r']),
        ('\n', ['\r\n', 'x\ry\n', 'z\r']),
        ('\r', ['\r', '\nx\r', 'y\nz\r']),
        ('\r\n', ['\r\n', 'x\ry\nz\r']),
    )
    for case in expected:
        newline = case[0]
        lines = case[1]
        with read_fixture(path, newline) as stream:
            assert isinstance(stream, io.TextIOBase)
            assert stream.readable() and not stream.writable()
            assert stream.encoding == 'utf-8' and stream.errors == 'strict'
            assert stream.fileno() == stream.buffer.fileno()
            assert stream.read(0) == '' and stream.newlines is None
            assert stream.read(LineLimit()) == '\u20ac\U0001f600'
            for line in lines:
                assert stream.readline() == line
            assert stream.read(None) == stream.readline() == ''
            history = ('\r', '\n', '\r\n') if newline in (None, '') else None
            assert stream.newlines == history
        assert stream.closed and stream.buffer.closed
        stream.close()
        try:
            stream.read(0)
            assert False
        except ValueError:
            pass
    with read_fixture(path) as stream:
        assert stream.readline(LineLimit()) == '\u20ac\U0001f600'
        assert stream.readline() == '\n'
        assert stream.read(-2) == 'x\ny\nz\n'
        try:
            stream.readline(None)
            assert False
        except TypeError:
            pass

    # The byte refill boundary cuts each noninitial byte of a four-byte scalar.
    padding = repeated('x', 8192)
    for split in (1, 2, 3):
        prefix = padding[:-split]
        with io.FileIO(path, 'wb') as raw:
            raw.write((prefix + '\U0001f600\r\n!').encode())
        with read_fixture(path) as stream:
            assert stream.readline() == prefix + '\U0001f600\n'
            assert stream.read() == '!'
    with io.FileIO(path, 'wb') as raw:
        raw.write((padding[:-1] + '\r\ny\r').encode())
    with read_fixture(path, '') as stream:
        assert stream.readline(8192) == padding[:-1] + '\r'
        assert stream.readline() == '\n'
        assert stream.readline() == 'y\r'
        assert stream.newlines == ('\r', '\r\n')
    with read_fixture(path, '\r\n') as stream:
        assert stream.readline() == padding[:-1] + '\r\n'
        assert stream.readline() == 'y\r'
    with read_fixture(path, '\r\n') as stream:
        assert stream.readline(8192) == padding[:-1] + '\r'
        assert stream.readline() == '\ny\r'

    with io.FileIO(path, 'wb') as raw:
        raw.write(repeated('x\n', 4100).encode())
    with read_fixture(path, '') as stream:
        assert stream.read(1) == 'x'
        assert stream.readline() == '\n'
        for i in range(4099):
            assert stream.readline(2) == 'x\n'
        assert stream.readline() == ''

    for case in (
        (b'x\xf0\x9f', 'unexpected end of data'),
        (b'x\xe2A', 'invalid continuation byte'),
        (b'x\x80', 'invalid start byte'),
    ):
        data = case[0]
        reason = case[1]
        with io.FileIO(path, 'wb') as raw:
            raw.write(data)
        with read_fixture(path) as stream:
            try:
                stream.read()
                assert False
            except UnicodeDecodeError as error:
                assert error.encoding == 'utf-8'
                assert error.object == data and error.start == 1
                assert error.reason == reason
    with io.FileIO(path, 'wb') as raw:
        raw.write(b'x\xe2')
    with read_fixture(path) as stream:
        assert stream.read(1) == 'x'
        try:
            stream.readline()
            assert False
        except UnicodeDecodeError as error:
            assert error.object == b'\xe2' and error.start == 0 and error.end == 1


def check_writing(path):
    large = repeated('\xe9', 5000)
    for flags in ((False, False), (False, True), (True, False)):
        line_buffering = flags[0]
        write_through = flags[1]
        raw = io.FileIO(path, 'wb')
        binary = io.BufferedWriter(raw, 4)
        with io.TextIOWrapper(binary, 'utf-8', 'strict', '\r\n',
                              line_buffering, write_through) as stream:
            assert stream.buffer is binary
            assert stream.writable() and not stream.readable()
            assert stream.line_buffering is line_buffering
            assert stream.write_through is write_through
            assert stream.write('\u20ac') == 1 and raw.tell() == 0
            assert stream.write('\U0001f600') == 1
            assert raw.tell() == (7 if write_through else 0)
            assert stream.write('\r') == 1
            if line_buffering:
                assert raw.tell() == 8
            assert stream.write('\n') == 1
            assert stream.flush() is None
            assert raw.tell() == 10
            assert stream.write(large) == 5000
            assert stream.write('!') == 1
        assert stream.closed and binary.closed and raw.closed
        with io.BufferedReader(io.FileIO(path, 'rb')) as reader:
            assert reader.read() == ('\u20ac\U0001f600\r\r\n' + large + '!').encode()
        try:
            stream.write(b'')
            assert False
        except TypeError:
            pass


path = 'clover-text-wrapper-' + str(os.getpid())
try:
    check_reading(path)
    check_writing(path)
finally:
    os.unlink(path)
