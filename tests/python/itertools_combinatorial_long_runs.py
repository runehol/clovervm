# Python test set -- itertools combinatorial iterators
#
# Portions adapted from CPython's Lib/test/test_itertools.py at v3.14.10.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

from itertools import combinations, combinations_with_replacement, permutations


factories = (combinations, combinations_with_replacement, permutations)


class MutableSource:
    def __iter__(self):
        return self

    def __next__(self):
        raise StopIteration


def one_then_stop(self):
    if hasattr(self, 'done'):
        raise StopIteration
    self.done = True
    return [8]


def make_unretained(factory):
    return factory([[7], [8], [9], [10], [11], [12]], 3)


def test_roots_caches_and_hot_iteration():
    for factory in factories:
        for _ in range(200):
            assert list(factory(MutableSource(), 1)) == []
    MutableSource.__next__ = one_then_stop
    for factory in factories:
        for _ in range(200):
            assert list(factory(MutableSource(), 1)) == [([8],)]
        selected = make_unretained(factory)
        first = next(selected)
        first[0].append(99)
        count = 1
        for row in selected:
            assert row.__class__ is tuple
            assert len(row) == 3
            assert first[0] == [7, 99]
            count += 1
        if factory is combinations:
            assert count == 20
        elif factory is combinations_with_replacement:
            assert count == 56
        else:
            assert count == 120
        selected = None
        for _ in range(20):
            assert list(factory([[1]], 1)) == [([1],)]
        assert first[0] == [7, 99]


test_roots_caches_and_hot_iteration()
