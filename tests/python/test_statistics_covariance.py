# Original regressions shared by CloverVM and CPython 3.14.10.
import math
import statistics as s


def raises(error, function, *args):
    try:
        function(*args)
    except error as caught:
        return caught
    raise AssertionError("expected exception")


covariance = s.covariance


class IntDelta(float):
    def __sub__(self, mean):
        return int(self)


class FloatDelta(float):
    def __sub__(self, mean):
        return float(self)


class TrueDelta(float):
    def __sub__(self, mean):
        return True


offset = 2**53
integer_deltas = [IntDelta(offset), IntDelta(1), IntDelta(-offset)]
float_deltas = [FloatDelta(offset), FloatDelta(1), FloatDelta(-offset)]
int_ones = [IntDelta(1), IntDelta(1), IntDelta(1)]
bool_ones = [TrueDelta(1), TrueDelta(1), TrueDelta(1)]
assert covariance(integer_deltas, int_ones) == 0.5
assert covariance(float_deltas, int_ones) == 0.5
assert covariance(int_ones, float_deltas) == 0.5
assert covariance(float_deltas, bool_ones) == 0.5
assert covariance(integer_deltas + [FloatDelta(1)], int_ones + [IntDelta(1)]) == 2 / 3

# The first mixed product rounds to 2**52 + 2. Its residual survives
# cancellation with the second product.
unit = math.ldexp(1.0, -52)
assert covariance([FloatDelta(1 + unit), FloatDelta(-1)],
                  [IntDelta(2**52 + 1), IntDelta(2**52 + 2)]) == unit

assert "covariance" in s.__all__
result = covariance([False, True, 2], (0.0, 2.0, 4.0))
assert result.__class__ is float and result == 2.0
assert covariance([1, 2, 3], [3, 2, 1]) == -1.0
assert covariance([1, 2, 3], [4, 4, 4]) == 0.0
assert covariance([1e12 + 1, 1e12 + 2, 1e12 + 3],
                  [-1e12 + 2, -1e12 + 4, -1e12 + 6]) == 2.0
# The means themselves round. The sample covariance of these original
# integers is 2, but centering about the binary64 means gives 4.
assert covariance([offset, offset + 2], [offset, offset + 2]) == 4.0
assert covariance([1, -1, 1, -1, 1, -1],
                  [1e16, -1e16, 1, -1, -1e16, 1e16]) == 0.4
# Summing the rounded products gives zero. Recovering their rounding errors
# yields the two surviving terms, each exactly -2**-54.
step = math.ldexp(1.0, -27)
assert covariance([1 + step, -1 - step, 1, -1],
                  [1 - step, -1 + step, -1, 1]) == -math.ldexp(1.0, -53) / 3
assert covariance([-0.0, 0.0], [1, 2]).hex() == "0x0.0p+0"
assert covariance([0.0, 1.0], [0.0, 2e-323]) == 1e-323
assert covariance([-1e-323, 1e-323, 0.0, 0.0, 0.0, 0.0],
                  [0.5, -0.5, 0.0, 0.0, 0.0, 0.0]).hex() == "-0x0.0p+0"

assert math.isnan(covariance([math.nan, 1], [1, 2]))
assert math.isnan(covariance([math.inf, 1], [1, 2]))
assert raises(ValueError, covariance, [math.inf, -math.inf], [1, 2]).args == (
    "-inf + inf in fsum",)
assert raises(OverflowError, covariance, [1e308, 1e308], [1, 2]).args == (
    "intermediate overflow in fsum",)
assert covariance([-1e200, 1e200], [-1e200, 1e200]) == math.inf
assert covariance([-1e154, 1e154], [-1e154, 1e154]) == math.inf
assert math.isnan(covariance([-1e200, 1e200, -1e200, 1e200],
                             [-1e200, 1e200, 1e200, -1e200]))
raises(OverflowError, covariance, [0, 10**400], [1, 2])
for bad in ("1", b"1", None):
    raises(TypeError, covariance, [0, bad], [1, 2])
raises(TypeError, covariance, iter([1, 2]), [1, 2])
raises(TypeError, covariance, [1, 2], iter([1, 2]))
raises(TypeError, covariance)
raises(TypeError, covariance, [])
raises(TypeError, covariance, [], [], [])
raises(TypeError, lambda: covariance([], y=[]))
raises(TypeError, lambda: covariance(x=[], y=[]))


events = []
failure = RuntimeError("input failure")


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
        if self.second is None:
            raise failure
        return SamplesCursor(self.name, self.second)


class SamplesCursor:
    def __init__(self, name, samples):
        self.name = name
        self.iterator = iter(samples)

    def __iter__(self):
        return self

    def __next__(self):
        events.append(("next", self.name))
        # Exercise live iterators and accumulator state during reentry.
        assert covariance((1, 2), (2, 4)) == 1.0
        return next(self.iterator)


length_checks = [("len", "x"), ("len", "y")]
first_pass = length_checks + [("iter", "x", 1), ("iter", "y", 1)]
both_passes = first_pass + [("iter", "x", 2), ("iter", "y", 2)]
pair = [("next", "x"), ("next", "y")]
for counts in ((0, 1), (1, 0), (1, 1), (0, 0)):
    x_count = counts[0]
    y_count = counts[1]
    events.clear()
    error = raises(s.StatisticsError, covariance,
                   Samples("x", x_count, (), ()), Samples("y", y_count, (), ()))
    if x_count != y_count:
        assert error.args == ("covariance requires that both inputs have same number of data points",)
    else:
        assert error.args == ("covariance requires at least two data points",)
    assert events == length_checks

events.clear()
raises(TypeError, covariance, Samples("x", 2, (None, None), ()),
       Samples("y", 2, (1, 2), ()))
assert events == length_checks + [("iter", "x", 1)]

events.clear()
assert raises(RuntimeError, covariance, Samples("x", 2, (1, 2), None),
              Samples("y", 2, (1, 2), (1, 2))) is failure
assert events == first_pass + [("iter", "x", 2)]

events.clear()
assert covariance(Samples("x", 2, (1, 2), (1, 2)),
                  Samples("y", 2, (1, 2), (1, 2))) == 0.5
assert events == both_passes + pair + pair + pair

# Both sides are polled for exhaustion. Equal second-pass lengths use
# the original sample count even when both inputs have become shorter.
for second_passes in (((1,), (1, 2)), ((1, 2), (1,))):
    left = second_passes[0]
    right = second_passes[1]
    events.clear()
    assert raises(ValueError, covariance, Samples("x", 2, (1, 2), left),
                  Samples("y", 2, (1, 2), right)).args == ("Inputs are not the same length",)
    assert events == both_passes + pair + pair
events.clear()
assert covariance(Samples("x", 2, (1, 2), (1,)),
                  Samples("y", 2, (1, 2), (1,))) == 0.25
assert events == both_passes + pair + pair


class Product:
    def __radd__(self, subtotal):
        events.append(("add", subtotal, subtotal.__class__ is int))
        return subtotal + 7


class Factor:
    def __mul__(self, other):
        events.append(("multiply", other))
        return Product()


class CallbackDelta(float):
    def __sub__(self, mean):
        events.append(("center", float(self)))
        return Factor()


class LoggedIntDelta(float):
    def __sub__(self, mean):
        value = int(self)
        events.append(("center right", value))
        return value


events.clear()
assert covariance([CallbackDelta(1), IntDelta(1)], [LoggedIntDelta(2), IntDelta(3)]) == 10.0
assert events == [
    ("center", 1.0), ("center right", 2), ("multiply", 2), ("add", 0, True),
]

events.clear()
assert covariance([IntDelta(2), FloatDelta(0.5), CallbackDelta(3)],
                  [IntDelta(3), IntDelta(5), IntDelta(1)]) == 7.75
assert events == [("center", 3.0), ("multiply", 1), ("add", 8.5, False)]


class OverflowingPrefixDelta(float):
    def __sub__(self, mean):
        if float(self) == 0.0:
            return 10**400
        raise failure


events.clear()
raises(OverflowError, covariance,
       [OverflowingPrefixDelta(0), FloatDelta(1), OverflowingPrefixDelta(2)],
       [LoggedIntDelta(1), LoggedIntDelta(1), LoggedIntDelta(1)])
assert events == [("center right", 1), ("center right", 1)]


class StoppingDelta(float):
    def __sub__(self, mean):
        events.append(("stop centering", float(self)))
        raise StopIteration


events.clear()
assert raises(RuntimeError, covariance,
              [StoppingDelta(1), IntDelta(2)],
              [LoggedIntDelta(1), LoggedIntDelta(2)]).args == ("generator raised StopIteration",)
assert events == [("stop centering", 1.0)]

events.clear()
assert raises(RuntimeError, covariance,
              [LoggedIntDelta(1), LoggedIntDelta(2)],
              [StoppingDelta(1), IntDelta(2)]).args == ("generator raised StopIteration",)
assert events == [("center right", 1), ("stop centering", 1.0)]
