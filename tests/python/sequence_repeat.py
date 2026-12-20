# Ordinary repetition, checked against CPython 3.14.10.
def columns(n):
    return [False] * n


def flags(n):
    return (False,) * n


for n in (3, 8, 1, 0, -2, True, False):
    a = columns(n)
    b = flags(n)
    assert len(a) == len(b) == max(n, 0)
    if n > 0:
        a[0] = True
        assert b[0] is False
        assert columns(n)[0] is False
    if n > 1:
        assert a[1] is False


class Count(int):
    def __index__(self):
        raise AssertionError


class Rows(list):
    def __iter__(self):
        raise AssertionError


class Pair(tuple):
    def __getitem__(self, index):
        raise AssertionError


class Reflected:
    def __rmul__(self, other):
        return other


child = []
rows = [child, 7]
pair = (child, 7)
assert rows * 1 is not rows
assert pair * 1 is pair
assert True * pair is pair
empty = ()
assert empty * (2 ** 62) is empty
assert [] * (2 ** 62) == []
assert not isinstance(Rows(rows) * 1, Rows)
assert not isinstance(Pair(pair) * 1, Pair)
assert list.__rmul__([child], 3)[2] is child
assert tuple.__mul__(pair, 2)[3] == 7
for source in (rows, pair, Rows(rows), Pair(pair)):
    assert source * Reflected() is source
    for count in (2, Count(3), True, False, 0, -1, -(2 ** 63)):
        for result in (source * count, count * source):
            assert len(result) == 2 * max(count, 0)
            for i in range(0, len(result), 2):
                assert result[i] is child
                assert result[i + 1] == 7
    try:
        source * 1.5
        assert False
    except TypeError:
        pass
    try:
        source * (2 ** 63 - 1)
        assert False
    except MemoryError:
        pass

for source in ([], ()):
    for count in (2 ** 63, -(2 ** 63) - 1):
        try:
            count * source
            assert False
        except OverflowError:
            pass

copies = [child] * 3
child.append(42)
assert copies[2][0] == 42
copies[0] = None
assert rows[0] is copies[1] is child
