# Python test set -- itertools cycle
#
# Basic cases adapted from CPython's Lib/test/test_itertools.py at v3.14.10.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

import itertools
from itertools import cycle


class Reentrant:
    def __init__(self, values, at, mode):
        self.values = iter(values)
        self.calls = 0
        self.at = at
        self.mode = mode
        self.nested = None

    def __iter__(self):
        return self

    def __next__(self):
        self.calls += 1
        if self.calls == self.at:
            self.nested = next(self.target, "empty")
            if self.mode == 1:
                return 99
            if self.mode == 2:
                raise ValueError("outer")
            if self.mode == 3:
                raise StopIteration("outer")
            return self.nested
        return next(self.values)


def test_long_replay_and_growth():
    selected = cycle([[1], [2], [3]])
    for i in range(900):
        assert next(selected) == [i % 3 + 1]
    selected = cycle(itertools.count())
    for i in range(600):
        assert next(selected) == i
    # Cyclic managed graph, source reachable only through cycle during calls.
    source = Reentrant([[5]], 1, 0)
    source.target = cycle(source)
    selected = source.target
    source = None
    assert next(selected) == [5]
    for i in range(100):
        assert next(selected) == [5]


test_long_replay_and_growth()
