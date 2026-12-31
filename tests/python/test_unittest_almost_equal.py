import unittest


class Failure(Exception):
    pass


class Case(unittest.TestCase):
    failureException = Failure


def raised(expected, method, *args, **kwargs):
    try:
        method(*args, **kwargs)
    except expected as error:
        return error
    raise AssertionError("expected an exception")


case = Case("setUp")
almost = case.assertAlmostEqual
not_almost = case.assertNotAlmostEqual
message = []

assert almost(first=0, second=4e-8) is None
assert not_almost(first=0, second=6e-8) is None
assert almost(2, 0, None, message, 2) is None
assert not_almost(0, 2, delta=1, msg=message) is None
assert raised(Failure, not_almost, 0, 2, delta=2, msg=message).args[0] is message
assert raised(Failure, almost, 0, 2, delta=1).args == (None,)

assert almost(0, 0.5, 0) is None
assert not_almost(0, 0.5000000000000001, 0) is None
assert almost(0, 0.049999999999999996, 1) is None
assert not_almost(0, 0.05, 1) is None
assert almost(0, 5, places=-1) is None
assert not_almost(0, 6, places=-1) is None
assert almost(0, 10**100, places=-101) is None
assert not_almost(0, 10**100, places=-100) is None

nan = float("nan")
inf = float("inf")
assert almost(inf, inf) is None
assert not_almost(inf, -inf) is None
assert not_almost(nan, 0) is None
raised(Failure, not_almost, inf, inf)
raised(Failure, almost, nan, 0)
raised(Failure, almost, 0, 1, delta=nan)
raised(Failure, not_almost, 0, 1, delta=nan)

assert almost("same", "same", places=1, delta=0) is None
raised(TypeError, not_almost, "same", "same")
assert raised(Failure, not_almost, 0, 0, places=1.0).args == (None,)
for method in (almost, not_almost):
    assert raised(TypeError, method, 0, 1, places=0, delta=0).args == (
        "specify delta or places not both",
    )
    raised(TypeError, method, 0, 1, places=1.0)
    raised(TypeError, method, 0)
    raised(TypeError, method, 0, 1, 2, None, None, 3)
    raised(TypeError, method, 0, 1, 2, places=3)
    raised(TypeError, method, 0, 1, precision=3)


events = []
callback_error = ValueError("callback")


class Operand:
    def __init__(self, equal):
        self.equal = equal

    def __eq__(self, other):
        events.append("eq")
        return self.equal

    def __sub__(self, other):
        events.append("sub")
        return Difference()


class Difference:
    def __abs__(self):
        events.append("abs")
        return self

    def __le__(self, other):
        events.append("le")
        return True

    def __gt__(self, other):
        events.append("gt")
        return True

    def __round__(self, places):
        events.append(("round", places))
        if places == 3:
            raise callback_error
        return 0


equal = Operand(True)
unequal = Operand(False)
assert almost(equal, 0, places=3, delta=0) is None
assert events == ["eq"]
events.clear()
raised(TypeError, not_almost, equal, 0, places=3, delta=0)
assert events == []
raised(Failure, not_almost, equal, 0, places=3)
assert events == ["sub", "abs", "eq"]

events.clear()
assert almost(unequal, 0) is None
assert events == ["eq", "sub", "abs", ("round", 7)]
events.clear()
assert raised(ValueError, not_almost, unequal, 0, places=3) is callback_error
assert events == ["sub", "abs", "eq", ("round", 3)]

events.clear()
assert almost(unequal, 0, delta=0) is None
assert events == ["eq", "sub", "abs", "le"]
events.clear()
assert not_almost(unequal, 0, delta=0) is None
assert events == ["sub", "abs", "eq", "gt"]
