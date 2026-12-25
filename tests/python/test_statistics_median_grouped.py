# Original regressions shared by CloverVM and CPython 3.14.10.
import math
import statistics as s


def raises(error, function, *args):
    try:
        function(*args)
    except error as caught:
        return caught
    raise AssertionError("expected exception")


grouped = s.median_grouped
assert "median_grouped" in s.__all__
odd = [2, 4, 2, 1, 2, 3, 2]
result = grouped(odd)
assert result.__class__ is float and result == 2.125
assert odd == [2, 4, 2, 1, 2, 3, 2]
assert grouped(data=iter([15, 5, 10, 15, 10, 10, 15, 20]), interval=5) == 12.5
assert grouped((1.0, 0.5, 0.5, 0.75), 0.25) == 0.625
assert grouped([0, 7], 2) == 6.0
assert grouped([0, 7], 0) == 7.0
assert grouped([0, 7], -2) == 8.0
assert grouped([True, False]) == 0.5
assert grouped([2**53 + 1]) == 9007199254740992.0

# Conversion follows ordering of the original values and uses only the
# selected midpoint. In particular, "03" and "3" lie in separate search bins.
assert grouped(["03", "3"], "2") == 2.0
assert grouped(["2", "0bad"], 0.0) == 2.0
assert grouped([b"2"], b"1") == 2.0
assert grouped([-0.0], -0.0).hex() == "0x0.0p+0"
assert grouped([math.inf]) == math.inf
assert math.isnan(grouped([math.nan]))
assert math.isnan(grouped([1], math.inf))
assert math.isnan(grouped([1], math.nan))

raises(TypeError, grouped)
raises(TypeError, grouped, [1], 1, 1)
raises(TypeError, lambda: grouped([1], data=[2]))
raises(TypeError, lambda: grouped([1], width=1))
assert raises(s.StatisticsError, grouped, iter([]), "bad").args == (
    "no median for empty data",)
raises(TypeError, grouped, [1, "2"], 10**400)
for data_and_interval in (([1], b"bad"), (["bad"], 1), ([10**400], "bad")):
    assert raises(TypeError, grouped, *data_and_interval).args == (
        "Value cannot be converted to a float",)
raises(TypeError, grouped, [1], None)
raises(OverflowError, grouped, ["bad"], 10**400)
raises(OverflowError, grouped, [10**400])


class Source:
    def __init__(self):
        self.acquired = False
        self.index = 0
        self.values = [6, 2, 4]

    def __iter__(self):
        assert self.acquired is False
        self.acquired = True
        return self

    def __next__(self):
        if self.index == len(self.values):
            raise StopIteration
        # Re-enter while the outer sort owns its temporary copy.
        assert grouped([10]) == 10.0
        value = self.values[self.index]
        self.index += 1
        return value


assert grouped(Source(), 2) == 4.0

comparison_error = ValueError("comparison failed")


class BadComparison:
    def __lt__(self, other):
        raise comparison_error


# Sorting a singleton performs no comparison. Bisection must still compare
# before converting the invalid interval, and must propagate the same error.
assert raises(ValueError, grouped, [BadComparison()], "bad") is comparison_error
