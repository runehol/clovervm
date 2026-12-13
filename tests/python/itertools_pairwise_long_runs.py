# Python test set -- itertools pairwise
#
# Portions adapted from CPython's Lib/test/test_itertools.py at v3.14.5,
# including test_pairwise_reenter and test_pairwise_reenter2.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

from itertools import pairwise


def test_hot_iteration():
    pairs = list(pairwise(range(240)))
    assert len(pairs) == 239
    position = 0
    for pair in pairs:
        assert pair == (position, position + 1)
        position += 1
    assert position == 239


test_hot_iteration()
