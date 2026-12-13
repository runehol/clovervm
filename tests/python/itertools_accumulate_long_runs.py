# Python test set -- itertools accumulate
#
# Portions adapted from CPython's Lib/test/test_itertools.py at v3.14.5.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

from itertools import accumulate


def test_hot_iteration():
    result = list(accumulate(range(240)))
    for i in range(240):
        assert result[i] == i * (i + 1) // 2


test_hot_iteration()
