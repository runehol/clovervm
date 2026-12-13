# Focused coverage for HeavyByteArray. The ordinary search and split
# fixtures exercise the exhaustive byte, bound, and separator matrices.

def check_search():
    source = bytearray(b'ababa')
    needle = bytearray(b'aba')
    assert source.find(needle) == 0
    assert source.rfind(needle, -10**100, 10**100) == 2
    assert source.index(needle) == 0 and source.rindex(needle) == 2
    assert source.count(needle) == 1
    assert source.startswith((b'x', needle, None))
    assert source.endswith((b'x', needle, None))
    assert source.find(b'', 6, 10**100) == -1
    assert source.count(b'', 4, 2) == 0
    assert bytearray().index(b'') == 0
    try:
        source.find(None, 'bad', 10**100)
    except TypeError as error:
        assert 'slice indices' in str(error)
    else:
        assert False

    needle.clear()
    assert source.rfind(needle) == 5 and source.count(needle) == 6
    needle.extend(b'ba')
    source.clear()
    for _ in range(128):
        source.extend(b'ba')
    assert source.find(needle) == 0 and source.rfind(needle) == 254
    source.reverse()
    assert source.find(needle) == 1 and source.rfind(needle) == 253
    assert source.count(needle) == 127
    assert not source.startswith(needle) and not source.endswith(needle)

    alphabet = bytearray(range(256))
    for value in (0, 127, 128, 255):
        needle = bytearray([value])
        assert alphabet.find(value) == value and alphabet.rfind(needle) == value
        assert alphabet.startswith((needle,), value, value + 1)
        assert alphabet.endswith(needle, value, value + 1)
    try:
        source.index(b'!')
    except ValueError as error:
        assert str(error) == 'subsection not found'
    else:
        assert False


class Separator(bytes):
    pass


def split_once(source, separator):
    return source.rsplit(separator, 1)


def partition_once(source, separator):
    return source.partition(separator)


def check_independent_pieces():
    for sep in (b':', Separator(b':'), bytearray(b':')):
        source = bytearray(b'a:b:c')
        assert split_once(source, sep) == [b'a:b', b'c']
        pieces = partition_once(source, sep)
        middle = pieces[1]
        assert pieces == (b'a', b':', b'b:c')
        assert middle.__class__ is bytearray and middle is not sep
        middle.append(33)
        assert source == b'a:b:c' and sep == b':'
        source[1] = 33
        assert partition_once(source, sep) == (b'a!b', b':', b'c')
        source.clear()
        assert split_once(source, sep) == [b'']
        if sep.__class__ is bytearray:
            sep.clear()
        assert pieces == (b'a', b':!', b'b:c')
    source = bytearray(b'aba')
    pieces = source.rpartition(source)
    assert pieces[0] is not pieces[2] and source is not pieces[1]
    pieces[0].append(33)
    source.clear()
    assert pieces == (b'!', b'aba', b'')

    for value in (0, 8, 9, 13, 14, 32, 128, 255):
        data = b'x' + bytes([value]) + b'x'
        expected = [b'x', b'x'] if value == 32 or 9 <= value <= 13 else [data]
        assert bytearray(data).split() == expected
        assert bytearray(data).rsplit() == expected


class SplitSource:
    def __init__(self):
        self.index = 0

    def __iter__(self):
        return self

    def __next__(self):
        if self.index == 2:
            raise StopIteration
        source = bytearray(b'a:b')
        separator = bytearray(b':')
        parts = source.split(separator)
        partitioned = source.rpartition(separator)
        source.clear()
        separator.clear()
        assert parts == [b'a', b'b']
        assert partitioned == (b'a', b':', b'b')
        value = parts[self.index][0]
        self.index += 1
        return value


def check_reentry():
    assert bytearray(SplitSource()) == b'ab'
    target = bytearray(b'x')
    target.extend(SplitSource())
    assert target == b'xab'


def repeated(data, count):
    size = len(data) * count
    while len(data) < size:
        data = data + data
    return data[:size]


def check_separator_widths():
    # 16/17 straddles the native short separator cutover.
    for width in (2, 16, 17, 128, 129):
        sep = bytearray(repeated(b'a', width - 1) + b'b')
        data = b'left' + bytes(sep) + b'right' + bytes(sep) + b'end'
        assert data.partition(sep)[1] is sep
        source = bytearray(data)
        assert source.split(sep) == [b'left', b'right', b'end']
        assert source.rsplit(sep, 1) == [b'left' + bytes(sep) + b'right', b'end']
        sep[-1] = 99
        assert source.split(sep) == [data]
        sep[-1] = 98
        assert source.rsplit(sep) == [b'left', b'right', b'end']

    for repeats in (2, 16):
        sep = repeated(b'ab', repeats) + b'a'
        data = sep + b'ba'
        for source in (data, bytearray(data)):
            assert source.split(sep) == [b'', b'ba']
            assert source.rsplit(sep) == [b'ab', b'']

    for width in (64, 4096, 32768):
        data = repeated(b'a', width * 2)
        for sep in (repeated(b'a', width) + b'b', b'b' + repeated(b'a', width)):
            assert data.split(sep)[0] is data
            assert data.rpartition(sep)[2] is data
            source = bytearray(data)
            pieces = source.rpartition(sep)
            assert pieces == (b'', b'', data)
            last = pieces[2]
            assert source.split(sep) == [data] and source.rsplit(sep) == [data]
            assert last is not source
            last[0] = 98
            assert source == data


check_search()
check_independent_pieces()
check_reentry()
check_separator_widths()
