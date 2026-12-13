# Python test set -- itertools selection iterators
#
# Portions adapted from CPython's Lib/test/test_itertools.py at v3.14.5.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

from itertools import compress, dropwhile, filterfalse, takewhile


def even(value):
    return value % 2 == 0


def false(value):
    return False


def true(value):
    return True


def test_hot_iteration():
    # Enough calls to exercise ordinary tiering in JIT-enabled test builds.
    assert list(compress(range(240), range(240))) == list(range(1, 240))
    assert list(filterfalse(even, range(240))) == list(range(1, 240, 2))
    assert list(takewhile(true, range(240))) == list(range(240))
    assert list(dropwhile(false, range(240))) == list(range(240))
    assert list(dropwhile(true, range(240))) == []


test_hot_iteration()
