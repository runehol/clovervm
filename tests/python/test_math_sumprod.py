# Original regressions shared by CloverVM and CPython 3.14.10.
import math


def raises(error, function, *args):
    try:
        function(*args)
    except error as caught:
        return caught
    raise AssertionError("expected exception")


sumprod = math.sumprod
empty = sumprod([], [])
assert empty.__class__ is int and empty == 0
big = 10**100
exact = sumprod([big, 1, -big], [big, True, big])
assert exact.__class__ is int and exact == 1

n = float(2**53)
samples = [n, 1.0, -n]
weights = [1, True, 1]
assert sumprod(samples, [1.0, 1.0, 1.0]) == 1.0
assert sumprod(samples, weights) == 1.0
assert sumprod(weights, samples) == 1.0
assert sumprod([2**53, 1, -(2**53), 1.0], [1, 1, 1, 1]) == 2.0

unit = math.ldexp(1.0, -52)
assert sumprod([1 + unit, -1.0], [2**52 + 1, 2**52 + 2]) == unit
assert sumprod([math.inf], [2]) == math.inf
assert math.isnan(sumprod([math.inf, -math.inf], [1, 1]))
assert math.isnan(sumprod([math.inf], [False]))
raises(OverflowError, sumprod, [10**400], [1.0])


events = []
failure = StopIteration("multiplication stopped")


class Cursor:
    def __init__(self, name, samples):
        self.name = name
        self.iterator = iter(samples)

    def __iter__(self):
        events.append(("iter", self.name))
        return self

    def __next__(self):
        events.append(("next", self.name))
        return next(self.iterator)


class Term:
    def __radd__(self, subtotal):
        events.append(("add", subtotal))
        return subtotal + 3


class Factor:
    def __mul__(self, other):
        events.append(("multiply", other))
        return Term()


class FailingFactor:
    def __mul__(self, other):
        raise failure


class FloatFactor(float):
    def __mul__(self, other):
        return 3


subclass_result = sumprod([FloatFactor(10.0)], [2.0])
assert subclass_result.__class__ is int and subclass_result == 3


iter_events = [("iter", "left"), ("iter", "right")]
next_events = [("next", "left"), ("next", "right")]
assert sumprod(Cursor("left", [2.0, Factor()]), Cursor("right", [2, 1])) == 7.0
assert events == iter_events + next_events + next_events + [
    ("multiply", 1), ("add", 4.0),
] + next_events

for lengths in (([], [1]), ([1], [])):
    events.clear()
    error = raises(ValueError, sumprod, Cursor("left", lengths[0]), Cursor("right", lengths[1]))
    assert error.args == ("Inputs are not the same length",)
    assert events == iter_events + next_events

assert raises(StopIteration, sumprod, [FailingFactor()], [1]) is failure
