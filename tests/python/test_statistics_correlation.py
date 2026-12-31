# Portions adapted from CPython's Lib/test/test_statistics.py at v3.14.10.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.
import math
import statistics as s
import sys


def raises(error, function, *args):
    try:
        function(*args)
    except error as caught:
        return caught
    raise AssertionError("expected exception")


correlation = s.correlation


class IntDelta(float):
    def __sub__(self, mean):
        return int(self)


class FloatDelta(float):
    def __sub__(self, mean):
        return float(self)


offset = 2**53
integer_deltas = [IntDelta(offset), IntDelta(1), IntDelta(-offset)]
int_ones = [IntDelta(1), IntDelta(1), IntDelta(1)]
float_ones = [FloatDelta(1), FloatDelta(1), FloatDelta(1)]
expected = "0x1.a20bd700c2c3fp-55"
assert correlation(integer_deltas, int_ones).hex() == expected
assert correlation(integer_deltas, float_ones).hex() == expected

assert "correlation" in s.__all__
result = correlation((False, True, 2), [0.0, 2.0, 4.0], method="linear")
assert result.__class__ is float and result == 1.0
assert correlation([1, 2, 3], [3, 2, 1]) == -1.0
assert correlation([1, 2, 3], [1, 3, 2]) == 0.5
assert correlation([-1, 0, 1], [0, 1, 0]).hex() == "0x0.0p+0"
assert correlation([2**53, 2**53 + 2], [1, 2]).hex() == "0x1.6a09e667f3bccp-1"

# A plain product sum loses the two surviving multiplication residuals.
step = math.ldexp(1.0, -27)
assert correlation([1 + step, -1 - step, 1, -1],
                   [1 - step, -1 + step, -1, 1]).hex() == "-0x1.0000000000000p-55"
# A plain sqrt of the product rounds the coefficient two ULPs lower.
assert correlation([0, 0, 3], [0, 2, 5]).hex() == "0x1.d5d7ea914b938p-1"

for scale in (1e100, 1e-100):
    assert correlation([-scale, scale], [-scale, scale]) == 1.0
# A nonzero subnormal product retains the reference's initial product rounding.
assert correlation([-1e-81, 1e-81], [-1e-81, 1e-81]).hex() == "0x1.ccb0536608d61p-1"
assert math.isnan(correlation([-1e154, 1e154], [-1e154, 1e154]))
assert correlation([-1e200, 1e200], [-1, 1]) == 0.0
constant_message = ("at least one of the inputs is constant",)
for pair in (([0, 0], [1, 2]), ([1, 2], [1, 1]), ([-1e-170, 1e-170], [-1, 1])):
    assert raises(s.StatisticsError, correlation, pair[0], pair[1]).args == constant_message
# Rounding the mean can leave a nonzero sum of squares for equal samples.
assert correlation([0.1, 0.1, 0.1], [1, 2, 3]) == 0.0
assert math.isnan(correlation([1, 1], [math.nan, 0]))
assert math.isnan(correlation([math.inf, 0], [1, 1]))
assert raises(ValueError, correlation, [math.inf, -math.inf], [1, 2]).args == (
    "-inf + inf in fsum",)
assert raises(OverflowError, correlation, [1e308, 1e308], [1, 2]).args == (
    "intermediate overflow in fsum",)

raises(TypeError, correlation)
raises(TypeError, correlation, [1, 2])
raises(TypeError, correlation, [1, 2], [1, 2], "linear")
raises(TypeError, lambda: correlation([1, 2], y=[1, 2]))
raises(TypeError, lambda: correlation(x=[1, 2], y=[1, 2]))
raises(TypeError, correlation, iter([1, 2]), [1, 2])
raises(TypeError, correlation, [1, 2], iter([1, 2]))
raises(TypeError, lambda: correlation([1, 2], [1, 2], method=[]))
assert raises(ValueError, lambda: correlation([1, 2], [1, 2], method="other")).args == (
    "Unknown method: 'other'",)
if sys.implementation.name == "clovervm":
    raises(NotImplementedError, lambda: correlation([1, 2], [1, 2], method="ranked"))


events = []
failure = StopIteration("subtraction failed")


class Sample(float):
    def __sub__(self, mean):
        value = float.__float__(self)
        events.append(("sub", value, mean))
        assert correlation([1, 2], [2, 4]) == 1.0
        return value - mean


class FailingSample(float):
    def __sub__(self, mean):
        raise failure


class Samples:
    def __init__(self, name, count, first, second):
        self.name = name
        self.count = count
        self.first = first
        self.second = second
        self.passes = 0

    def __len__(self):
        events.append(("len", self.name))
        return self.count

    def __iter__(self):
        self.passes += 1
        events.append(("iter", self.name, self.passes))
        if self.passes == 1:
            return iter(self.first)
        assert self.passes == 2
        return iter(self.second)


length_checks = [("len", "x"), ("len", "y")]
mismatch = ("correlation requires that both inputs have same number of data points",)
too_short = ("correlation requires at least two data points",)
for case in ((0, 1, mismatch), (1, 0, mismatch), (1, 1, too_short), (0, 0, too_short)):
    events.clear()
    x = Samples("x", case[0], (), ())
    y = Samples("y", case[1], (), ())
    assert raises(s.StatisticsError, lambda: correlation(x, y, method=[])).args == case[2]
    assert events == length_checks

events.clear()
x = Samples("x", 2, (), ())
y = Samples("y", 2, (), ())
raises(ValueError, lambda: correlation(x, y, method="other"))
assert events == length_checks

events.clear()
x = Samples("x", 2, (1, 2), (Sample(1), Sample(2)))
y = Samples("y", 2, (2, 4), (Sample(2), Sample(4)))
assert correlation(x, y) == 1.0
means = length_checks + [("iter", "x", 1), ("iter", "y", 1)]
assert events == means + [
    ("iter", "x", 2), ("sub", 1.0, 1.5), ("sub", 2.0, 1.5),
    ("iter", "y", 2), ("sub", 2.0, 3.0), ("sub", 4.0, 3.0),
]

events.clear()
x = Samples("x", 2, (1, 2), (FailingSample(1),))
y = Samples("y", 2, (2, 4), (Sample(2), Sample(4)))
assert raises(StopIteration, correlation, x, y) is failure
assert events == means + [("iter", "x", 2)]

events.clear()
x = Samples("x", 2, (1, 2), (Sample(1),))
y = Samples("y", 2, (2, 4), (Sample(2), Sample(4)))
assert raises(ValueError, correlation, x, y).args == ("Inputs are not the same length",)
assert events == means + [
    ("iter", "x", 2), ("sub", 1.0, 1.5),
    ("iter", "y", 2), ("sub", 2.0, 3.0), ("sub", 4.0, 3.0),
]
assert correlation(Samples("x", 2, (1, 2), (1,)),
                   Samples("y", 2, (2, 4), (2,))) == 1.0
