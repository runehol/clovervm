# Python test set -- itertools batched
#
# Portions adapted from CPython's Lib/test/test_itertools.py at v3.14.5.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

from itertools import batched


def test_hot_iteration():
    batches = list(batched(range(720), 3, strict=True))
    assert len(batches) == 240
    for i in range(240):
        assert batches[i] == (3*i, 3*i+1, 3*i+2)


def test_length_matrix():
    for size in range(1, 6):
        for length in range(15):
            batches = list(batched(range(length), size))
            flattened = []
            for batch in batches:
                assert batch.__class__ is tuple
                assert 1 <= len(batch) <= size
                flattened.extend(batch)
            assert flattened == list(range(length))
            for batch in batches[:-1]:
                assert len(batch) == size


test_length_matrix()
test_hot_iteration()
