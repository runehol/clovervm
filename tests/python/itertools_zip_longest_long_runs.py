# Python test set -- itertools zip_longest
#
# Portions adapted from CPython's Lib/test/test_itertools.py at v3.14.5.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

from itertools import zip_longest


def raises(kind, function, /, *args, **kwargs):
    try:
        function(*args, **kwargs)
    except kind as caught:
        return caught
    raise AssertionError("expected exception")


class MutableSource:
    def __iter__(self):
        return self

    def __next__(self):
        return 1


def replacement_next(self):
    return 2


def exhausted_next(self):
    raise StopIteration("stop")


def test_source_next_invalidation():
    selected = zip_longest(MutableSource())
    for _ in range(300):
        assert next(selected) == (1,)
    MutableSource.__next__ = replacement_next
    for _ in range(300):
        assert next(selected) == (2,)
    MutableSource.__next__ = exhausted_next
    assert raises(StopIteration, next, selected).args == ()
    MutableSource.__next__ = replacement_next
    assert next(selected, "done") == "done"


def test_hot_iteration_and_retained_rows():
    rows = list(zip_longest(range(720), range(360), fillvalue="F"))
    assert len(rows) == 720
    for index in range(720):
        if index < 360:
            assert rows[index] == (index, index)
        else:
            assert rows[index] == (index, "F")
    rows = list(zip_longest([[1], [2]], [[3]]))
    assert rows == [([1], [3]), ([2], None)]
    rows[0][0].append(9)
    assert rows == [([1, 9], [3]), ([2], None)]


test_source_next_invalidation()
test_hot_iteration_and_retained_rows()
