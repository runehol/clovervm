# Python test set -- itertools count
#
# Portions adapted from CPython's Lib/test/test_itertools.py at v3.14.5.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

from itertools import count, islice


def test_hot_iteration():
    assert list(islice(count(), 240)) == list(range(240))
    assert list(islice(count(0.5, 0.5), 240))[-1] == 120.0


test_hot_iteration()
