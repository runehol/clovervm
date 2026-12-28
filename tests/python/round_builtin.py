import builtins
import math


assert builtins.round is round
assert round(number=2.5) == 2
assert round(ndigits=0, number=3.5) == 4.0
assert round(2.5, ndigits=None).__class__ is int
assert round(2.5, False).__class__ is float


class Rounded:
    def __round__(self, *args):
        return args


class Inherited(Rounded):
    pass


number = Inherited()
number.__round__ = 42
assert round(number) == ()
assert round(number, None) == ()
token = []
assert round(number, token)[0] is token
Rounded.__round__ = lambda self: NotImplemented
assert round(number) is NotImplemented


class RoundDescriptor:
    def __get__(self, instance, owner):
        assert owner is WithDescriptor
        return instance.hook


class WithDescriptor:
    __round__ = RoundDescriptor()

    def hook(self, *args):
        return args


assert round(WithDescriptor(), None) == ()
assert round(WithDescriptor(), 10**80) == (10**80,)


class FailingDescriptor:
    def __get__(self, instance, owner):
        raise ValueError("round descriptor")


class WithFailingDescriptor:
    __round__ = FailingDescriptor()


try:
    round(WithFailingDescriptor())
except ValueError as error:
    assert str(error) == "round descriptor"
else:
    raise AssertionError("descriptor error must propagate")


def expect_type_error(call):
    try:
        call()
    except TypeError:
        return
    raise AssertionError("expected TypeError")


expect_type_error(lambda: round())
expect_type_error(lambda: round(1, 2, 3))
expect_type_error(lambda: round(1, number=2))
expect_type_error(lambda: round(value=1))
expect_type_error(lambda: round("1"))
expect_type_error(lambda: int.__round__(2.0))
expect_type_error(lambda: float.__round__(2))
expect_type_error(lambda: int.__round__(1, ndigits=0))
expect_type_error(lambda: float.__round__(1.0, ndigits=0))
expect_type_error(lambda: round(12, 1.0))
expect_type_error(lambda: round(math.inf, 1.0))


class MissingRound(AttributeError):
    pass


class MissingDescriptor:
    def __get__(self, instance, owner):
        raise MissingRound("descriptor")


class WithMissingDescriptor:
    __round__ = MissingDescriptor()


class WithFailingMethod:
    def __round__(self):
        raise MissingRound("method")


expect_type_error(lambda: round(WithMissingDescriptor()))
try:
    round(WithFailingMethod())
except MissingRound as error:
    assert str(error) == "method"
else:
    raise AssertionError("method error must propagate")


class StoredInt(int):
    def __index__(self):
        raise AssertionError("stored precision must bypass __index__")

    def __int__(self):
        raise AssertionError("round must use the stored payload")


class FloatOverride(float):
    def __round__(self, *args):
        return args


float_subclass = FloatOverride(2.5)
assert round(float_subclass, None) == ()
assert round(float_subclass, 0) == (0,)
assert float.__round__(float_subclass, None) == 2
assert float.__round__(float_subclass, 0).__class__ is float
assert round(StoredInt(25), StoredInt(-1)) == 20
assert round(StoredInt(10**40), None).__class__ is int
assert int.__round__(StoredInt(10**40), True) == 10**40
assert int.__round__(True, None).__class__ is int
assert round(True, -1) == 0
assert round(7, 10**80) == 7
assert round(7, -300) == 0

for case in ((5, 0), (15, 20), (25, 20), (35, 40)):
    value = case[0]
    expected = case[1]
    assert round(value, -1) == expected
    assert round(-value, -1) == -expected

power = 10**40
for case in (
    (-1, 2 * power), (0, 2 * power), (1, 3 * power),
):
    value = 2 * power + power // 2 + case[0]
    expected = case[1]
    assert round(value, -40) == expected
    assert round(-value, -40) == -expected
assert round(35 * power // 10, -40) == 4 * power


for case in ((2.5, 2), (3.5, 4), (-2.5, -2), (-3.5, -4)):
    value = case[0]
    expected = case[1]
    assert round(value) == expected
    assert round(value).__class__ is int
    assert round(value, 0) == expected
    assert round(value, 0).__class__ is float
assert round(0.05, 1) == 0.1
assert round(2.675, 2) == 2.67
assert round(1.25, StoredInt(1)) == 1.2
assert round(-1.75, 1) == -1.8
assert round(250.0, -2) == 200.0
assert round(-350.0, -2) == -400.0
assert round(-0.5, 0).hex() == "-0x0.0p+0"
assert round(-0.05, -1).hex() == "-0x0.0p+0"
assert round(-0.0, 10**80).hex() == "-0x0.0p+0"
assert round(-1.0, -(10**80)).hex() == "-0x0.0p+0"
assert round(1.25, 10**80) == 1.25
assert round(5e-324, 323) == 0.0
assert round(5e-324, 324) == 5e-324
assert round(1.7976931348623157e308, -309) == 0.0
assert round(1.7976931348623157e308) == 2**1024 - 2**971

try:
    round(1.7976931348623157e308, -308)
except OverflowError:
    pass
else:
    raise AssertionError("rounded value should overflow binary64")

for value in (math.inf, -math.inf):
    assert round(value, -(10**80)) == value
    try:
        round(value)
    except OverflowError:
        pass
    else:
        raise AssertionError("infinity cannot round to an integer")

assert math.isnan(round(math.nan, 0))
try:
    round(math.nan, None)
except ValueError:
    pass
else:
    raise AssertionError("NaN cannot round to an integer")
