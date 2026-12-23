def store(target, key, source):
    target[key] = source


values = [0, 1, 2]
store(values, slice(None, 2), [1, 0])
assert values == [1, 0, 2]
assert list.__setitem__(values, slice(-100, 100, 1), [3, 4]) is None
assert values == [3, 4]
values[1:0] = [5, 6]
assert values == [3, 5, 6, 4]
values[1:3:True] = []
assert values == [3, 4]
values[100:] = [7]
assert values == [3, 4, 7]
values[:-100] = []
assert values == [3, 4, 7]

values[:] = values
assert values == [3, 4, 7]
values[1:2] = values
assert values == [3, 3, 4, 7, 7]
values[:0] = values
assert values == [3, 3, 4, 7, 7, 3, 3, 4, 7, 7]


class ListChild(list):
    def __iter__(self):
        raise RuntimeError("unexpected RHS iteration")


class Override(list):
    def __setitem__(self, key, source):
        assert key.start is None and key.stop == 2 and key.step is None
        assert source == [8, 9]
        self.append(10)


target = Override([0, 1, 2])
store(target, slice(None, 2), [8, 9])
assert target == [0, 1, 2, 10]
list.__setitem__(target, slice(None, 2), [8, 9])
assert target == [8, 9, 2, 10]
inherited = ListChild([0, 1, 2])
store(inherited, slice(None, 2), [8, 9])
assert inherited == [8, 9, 2]

key = slice(None, 2)
for source in ((4, 5), {4: 5}, ListChild([4, 5]), 4):
    target = [0, 1, 2]
    store(target, key, [8, 9])
    try:
        store(target, key, source)
    except TypeError:
        assert target == [8, 9, 2]
    else:
        raise AssertionError
    store(target, key, [0, 1])
    assert target == [0, 1, 2]

target = [0, 1, 2, 3, 4]
store(target, slice(-100, 100, 2), [5, 6, 7])
assert target == [5, 1, 6, 3, 7]
assert list.__setitem__(target, slice(100, -100, -2), [8, 9, 10]) is None
assert target == [10, 1, 9, 3, 8]
target[::-1] = target
assert target == [8, 3, 9, 1, 10]
target[3:1:2] = []
target[1:3:-1] = []
assert target == [8, 3, 9, 1, 10]

for case in (
    (slice(None, None, 2), []),
    (slice(None, None, -2), [0, 1]),
    (slice(None, None, 2), [0, 1, 2, 3]),
    (slice(1, 3, -1), [0]),
    (slice(None, None, -2), target),
):
    try:
        store(target, case[0], case[1])
    except ValueError:
        assert target == [8, 3, 9, 1, 10]
    else:
        raise AssertionError

key = slice(None, None, -1)
store(target, key, [1, 2, 3, 4, 5])
try:
    store(target, key, (1, 2, 3, 4, 5))
except TypeError:
    assert target == [5, 4, 3, 2, 1]
else:
    raise AssertionError
store(target, key, [6, 7, 8, 9, 10])
assert target == [10, 9, 8, 7, 6]

try:
    store(target, slice(None, 2, 0), ())
except ValueError:
    assert target == [10, 9, 8, 7, 6]
else:
    raise AssertionError


def check_managed_replacement():
    import gc

    target = [0, 1, 2]

    def replace(key, values):
        # The replacement and its elements are created in this frame.
        replacement = []
        for value in values:
            replacement.append([value])
        target[key] = replacement

    gc.collect(0)
    replace(slice(None, 2), (10, 20))
    gc.collect(0)
    assert target == [[10], [20], 2]

    replace(slice(1, 2), (30, 40, 50))
    gc.collect(0)
    assert target == [[10], [30], [40], [50], 2]

    replace(slice(None, 2), (60,))
    gc.collect(0)
    assert target == [[60], [40], [50], 2]

    replace(slice(None, None, -2), (70, 80))
    gc.collect(0)
    assert target == [[60], [80], [50], [70]]
    target[::-1] = target
    gc.collect(0)
    assert target == [[70], [50], [80], [60]]

    target[1:3] = target[2:0:-1]
    gc.collect(0)
    assert target == [[70], [80], [50], [60]]
    target = target[1:3]
    gc.collect(0)
    assert target == [[80], [50]]


check_managed_replacement()


def check_managed_slice_keys():
    import gc

    key = slice([10], [20], [30])
    omitted_step = slice([40], [50])
    gc.collect(0)
    assert key.start == [10] and key.stop == [20] and key.step == [30]
    assert omitted_step.start == [40] and omitted_step.stop == [50]
    assert omitted_step.step is None


check_managed_slice_keys()


def sort_with_slice(replacement):
    target = [2, 1]

    def key(item):
        target[:] = replacement
        return item

    target.sort(key=key)
    return target


assert sort_with_slice([]) == [1, 2]
try:
    sort_with_slice([3])
except ValueError:
    pass
else:
    raise AssertionError
