# Python test set -- itertools product
#
# Portions adapted from CPython's Lib/test/test_itertools.py at v3.14.10.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

from itertools import product


class MutableSource:
    def __iter__(self):
        return self

    def __next__(self):
        raise StopIteration


def one_then_stop(self):
    if hasattr(self, 'done'):
        raise StopIteration
    self.done = True
    return 8


def test_cache_and_hot_iteration():
    for _ in range(300):
        assert list(product(MutableSource())) == []
    MutableSource.__next__ = one_then_stop
    for _ in range(300):
        assert list(product(MutableSource())) == [(8,)]
    selected = product(range(25), range(25))
    index = 0
    for row in selected:
        assert row.__class__ is tuple
        assert row == (index // 25, index % 25)
        index += 1
    assert index == 625
    assert next(selected, 'done') == 'done'


def make_unretained_product():
    item = [7]
    # No source or external item reference survives this function.
    return product([item], range(300))


def test_pool_and_result_roots():
    selected = make_unretained_product()
    first = next(selected)
    first[0].append(8)
    for index in range(1, 300):
        row = next(selected)
        assert row[0] is first[0]
        assert row == ([7, 8], index)
        assert first == ([7, 8], 0)
    assert next(selected, 'done') == 'done'
    selected = None
    # An independently retained result survives wrapper/pool reclamation.
    for _ in range(30):
        assert list(product([1, 2], [3])) == [(1, 3), (2, 3)]
    assert first == ([7, 8], 0)


test_cache_and_hot_iteration()
test_pool_and_result_roots()
