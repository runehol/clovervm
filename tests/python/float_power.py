def raises(error, function, *args):
    try:
        function(*args)
    except error:
        return
    assert False


def power(base, exponent):
    return base ** exponent


def augmented(base, exponent):
    base **= exponent
    return base


assert 2.0 ** 2 == 4.0
assert (2.0 ** -512).hex() == "0x1.0000000000000p-512"
assert pow(2.0, 3) == 8.0
assert pow(2, 3.0, None) == 8.0
assert float.__pow__(2.0, 3, None) == 8.0
assert float.__rpow__(3.0, 2, None) == 8.0
assert float.__pow__(2.0, "3") is NotImplemented
assert float.__rpow__(2.0, "3") is NotImplemented
assert augmented(2.0, 3) == 8.0
assert augmented(2, 3.0) == 8.0

assert power(2.0, False).__class__ is float
assert power(2.0, False) == 1.0
assert power(True, 3.0) == 1.0
assert power(4.0, 0.5) == 2.0
big = 2 ** 100
assert power(big, 0.5) == 2.0 ** 50
assert power(0.5, big) == 0.0
assert power(-1.0, 2 ** 60 + 1) == 1.0
huge = 2 ** 2000
raises(OverflowError, power, huge, 0.0)
raises(OverflowError, power, 1.0, huge)
raises(TypeError, float.__pow__, 2, 3)
raises(TypeError, float.__rpow__, 2, 3, 5)
raises(TypeError, float.__pow__, 2.0, huge, 5)
raises(TypeError, float.__rpow__, 3.0, huge, 5)
raises(TypeError, pow, 2.0, 3, 5)
raises(TypeError, pow, 2, 3.0, 5)
raises(TypeError, pow, 2, 3, 5.0)

nan = float("nan")
inf = float("inf")
assert power(nan, 0.0) == 1.0
assert power(1.0, nan) == 1.0
nan_result = power(-1.0, nan)
assert nan_result != nan_result
assert power(-1.0, inf) == power(-1.0, -inf) == 1.0
assert power(0.5, inf) == power(2.0, -inf) == 0.0
assert power(2.0, inf) == power(0.5, -inf) == inf
assert power(-inf, 3.0) == -inf
assert power(-inf, 0.5) == inf
assert power(-inf, -3.0).hex() == "-0x0.0p+0"
assert power(-0.0, 3.0).hex() == "-0x0.0p+0"
assert power(-0.0, 0.5).hex() == "0x0.0p+0"
assert power(-0.0, -inf) == inf
assert power(-0.0, 0.0) == 1.0
assert power(2.0, -1074) == 5e-324
assert power(-2.0, -1075).hex() == "-0x0.0p+0"
raises(ZeroDivisionError, power, -0.0, -1)
raises(ZeroDivisionError, power, 0, -1.0)
raises(OverflowError, power, 2.0, 1024)


class IntPayload(int):
    def __float__(self):
        raise AssertionError("conversion called __float__")


class FloatPayload(float):
    pass


assert power(FloatPayload(4.0), IntPayload(2)) == 16.0
assert power(IntPayload(4), FloatPayload(0.5)) == 2.0


class Override(float):
    def __rpow__(self, other, modulo=None):
        return other, modulo


assert power(2.0, Override(3.0)) == (2.0, None)
assert pow(2.0, Override(3.0), 5) == (2.0, 5)
assert pow(2, Override(3.0), 5) == (2, 5)


def decline(self, other, modulo=None):
    return NotImplemented


def reflected_site(exponent):
    return 2.0 ** exponent


for iteration in range(4):
    assert reflected_site(Override(3.0)) == (2.0, None)
Override.__rpow__ = decline
assert reflected_site(Override(3.0)) == 8.0


class Foreign:
    def __rpow__(self, other, modulo=None):
        return other, modulo


assert power(2.0, Foreign()) == (2.0, None)
raises(TypeError, pow, 2.0, Foreign(), 5)


def normal_site(base, exponent):
    return base ** exponent


def mixed_site(base, exponent):
    return base ** exponent


for iteration in range(4):
    assert normal_site(2.0, 3.0) == 8.0
    assert mixed_site(2, 3.0) == 8.0
raises(OverflowError, normal_site, 2.0, 1024.0)
raises(ZeroDivisionError, mixed_site, 0, -1.0)

# CloverVM deliberately rejects results that would require a complex value.
raises(NotImplementedError, normal_site, -4.0, 0.5)
raises(NotImplementedError, mixed_site, -4, 0.5)
assert normal_site(-4.0, 3.0) == -64.0
assert mixed_site(-4, 3.0) == -64.0
