# Original regressions shared by CloverVM and CPython 3.14.10.
import math
import statistics as s
import sys


def raises(error, function, *args):
    try:
        function(*args)
    except error as caught:
        return caught
    raise AssertionError("expected exception")


class IntSample(int):
    pass


class FloatSample(float):
    pass


assert "fmean" in s.__all__
result = s.fmean([False, True, IntSample(3), FloatSample(4)])
assert result.__class__ is float and result == 2.0
assert s.fmean((2, 4), None) == 3.0
assert s.fmean(data=[2, 4], weights=None) == 3.0
assert s.fmean(range(4), weights=None) == 1.5
assert s.fmean([1e16, 1, -1e16]) == 1.0 / 3
assert s.fmean([2**53 + 1, -2**53, 3]) == 1.0
assert s.fmean([10**300, -(10**300), 3]) == 1.0
assert s.fmean([-0.0]).hex() == "0x0.0p+0"
assert s.fmean([-5e-324, 0.0]).hex() == "-0x0.0p+0"
assert s.fmean([1, math.inf]) == math.inf
assert s.fmean([1, -math.inf]) == -math.inf
assert math.isnan(s.fmean([math.nan, math.inf]))
assert raises(ValueError, s.fmean, [math.inf, -math.inf]).args == (
    "-inf + inf in fsum",)
assert raises(OverflowError, s.fmean, [1e308, 1e308, -1e308]).args == (
    "intermediate overflow in fsum",)
raises(OverflowError, s.fmean, [10**400])
for data in (None, 42, ["4"], [b"4"], [None]):
    raises(TypeError, s.fmean, data)
for data in ([], iter([])):
    assert raises(s.StatisticsError, s.fmean, data).args == (
        "fmean requires at least one data point",)
raises(TypeError, s.fmean)
raises(TypeError, s.fmean, [], None, None)
raises(TypeError, lambda: s.fmean([], data=[]))
raises(TypeError, lambda: s.fmean([], other=None))


events = []
failure = RuntimeError("source failure")
acquisition_stop = StopIteration("acquisition")


class Source:
    def __init__(self, values, error=None, reenter=False):
        self.values = values
        self.index = 0
        self.error = error
        self.reenter = reenter
        self.acquired = False

    def __iter__(self):
        events.append("iter")
        assert self.acquired is False
        self.acquired = True
        return self

    def __next__(self):
        events.append(self.index)
        if self.index == len(self.values):
            if self.error is not None:
                raise self.error
            raise StopIteration
        if self.reenter:
            assert s.fmean(iter([12, 16])) == 14.0
        sample = self.values[self.index]
        self.index += 1
        return sample


class Sized(Source):
    def __len__(self):
        events.append("len")
        if self.reenter:
            assert s.fmean(iter([2, 4])) == 3.0
        return self.reported


class NoLength(Source):
    def __len__(self):
        events.append("len")
        raise TypeError("length unavailable")


class BadLength(Source):
    def __len__(self):
        events.append("len")
        raise failure


class BadAcquisition:
    def __init__(self, error):
        self.error = error

    def __iter__(self):
        events.append("iter")
        raise self.error


class SizedBadAcquisition(BadAcquisition):
    def __len__(self):
        events.append("len")
        return 1


assert s.fmean(Source([4, 8], reenter=True)) == 6.0
assert events == ["iter", 0, 1, 2]
events.clear()
source = Sized([4, 8], reenter=True)
source.reported = 3
assert s.fmean(source) == 4.0
assert events == ["len", "iter", 0, 1, 2]
events.clear()
assert s.fmean(NoLength([4, 8])) == 6.0
assert events == ["len", "iter", 0, 1, 2]
events.clear()
source = Sized([4, 8])
source.reported = 0
raises(s.StatisticsError, s.fmean, source)
assert events == ["len", "iter", 0, 1, 2]
events.clear()
source = Sized([4], failure)
source.reported = 0
assert raises(RuntimeError, s.fmean, source) is failure
assert events == ["len", "iter", 0, 1]
events.clear()
assert raises(RuntimeError, s.fmean, BadLength([4])) is failure
assert events == ["len"]

for acquisition in (BadAcquisition, SizedBadAcquisition):
    events.clear()
    assert raises(RuntimeError, s.fmean, acquisition(failure)) is failure
    expected = ["iter"] if acquisition is BadAcquisition else ["len", "iter"]
    assert events == expected
    events.clear()
    assert raises(StopIteration, s.fmean, acquisition(acquisition_stop)) is acquisition_stop
    assert events == expected

for data in ([math.nan], [math.inf, -math.inf]):
    events.clear()
    assert raises(RuntimeError, s.fmean, Source(data, failure)) is failure
    assert events == ["iter"] + list(range(len(data) + 1))
events.clear()
raises(TypeError, s.fmean, Source([math.inf, -math.inf, None], failure))
assert events == ["iter", 0, 1, 2]
events.clear()
raises(OverflowError, s.fmean, Source([1e308, 1e308, None], failure))
assert events == ["iter", 0, 1]

result = s.fmean([2, 4], (1, 3))
assert result.__class__ is float and result == 3.5
assert s.fmean(data=[2, 4], weights=[-1, -3]) == 3.5
assert s.fmean([2, 4], [True, False]) == 2.0
assert s.fmean([1e16, 1.0, -1e16], [1.0, 1.0, 1.0]) == 1.0 / 3.0
assert s.fmean([2**64, -float(2**64), 2.0], [1, 1, 1]) == 2.0 / 3.0
if sys.implementation.name == "clovervm":
    # sumprod retains compensation after products outside the machine-int range.
    big = 2**62
    assert s.fmean([big, -big, 1e16, 1.0, -1e16], [3, 3, 1, 1, 1]) == 1.0 / 9.0

events.clear()
assert s.fmean(BadLength([2, 4], reenter=True), weights=Source([1, 3])) == 3.5
assert events == ["iter", 0, 1, 2, "iter", 0, 1, 2]


class WeightList(list):
    def __iter__(self):
        events.append("weights")
        return iter([1, 3])


events.clear()
assert s.fmean(Source([2, 4]), WeightList()) == 3.5
assert events == ["iter", "weights", 0, 1, 2, "weights"]

for pair in (([2], [1, 3]), ([2, 4, 8], [1])):
    events.clear()
    assert raises(s.StatisticsError, s.fmean, Source(pair[0]), pair[1]).args == (
        "data and weights must be the same length",)
    assert events == ["iter", 0, 1]

events.clear()
raises(TypeError, s.fmean, Source([2]), False)
assert events == []

value_failure = ValueError("callback failure")
events.clear()
assert raises(ValueError, s.fmean, Source([2]), Source([1], value_failure)) is value_failure
assert events == ["iter", 0, 1]
events.clear()
assert raises(s.StatisticsError, s.fmean, Source([2], value_failure), [1]).args == (
    "data and weights must be the same length",)
assert events == ["iter", 0, 1]


class BadProduct:
    def __init__(self, error):
        self.error = error

    def __mul__(self, weight):
        raise self.error


assert raises(s.StatisticsError, s.fmean, [BadProduct(value_failure)], [1]).args == (
    "data and weights must be the same length",)
assert raises(RuntimeError, s.fmean, [BadProduct(failure)], [1]) is failure
assert raises(StopIteration, s.fmean, [BadProduct(acquisition_stop)], [1]) is acquisition_stop

for pair in (([], []), ([2, 4], [-1, 1]), ([math.nan], [-0.0])):
    assert raises(s.StatisticsError, s.fmean, pair[0], pair[1]).args == (
        "sum of weights must be non-zero",)

assert s.fmean([math.inf], [1]) == math.inf
assert math.isnan(s.fmean([math.inf, -math.inf], [1, 1]))
assert math.isnan(s.fmean([2], [math.inf]))
assert math.isnan(s.fmean([2], [math.nan]))
error = raises(ValueError, s.fmean, [2, 4], [math.inf, -math.inf])
assert error.__class__ is ValueError and error.args == ("-inf + inf in fsum",)
assert raises(OverflowError, s.fmean, [1, 1], [1e308, 1e308]).args == (
    "intermediate overflow in fsum",)
assert raises(s.StatisticsError, s.fmean, [2, 4], [math.inf]).args == (
    "data and weights must be the same length",)
