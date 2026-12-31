import math


class IntPayload(int):
    pass


class FloatPayload(float):
    pass


huge_int = 10**1000
for round_int in (math.ceil, math.floor, math.trunc):
    rounded_bool = round_int(True)
    assert rounded_bool == 1 and rounded_bool.__class__ is int
    rounded_subclass = round_int(IntPayload(2**100 + 1))
    assert rounded_subclass == 2**100 + 1 and rounded_subclass.__class__ is int
    assert round_int(-huge_int) == -huge_int
    assert round_int(FloatPayload(2.0**100)) == 2**100
    for case in ((math.nan, ValueError), (math.inf, OverflowError),
                 ("2", TypeError)):
        error = case[1]
        try:
            round_int(case[0])
            assert False
        except error:
            pass

assert math.pow(True, 3) == 1.0
assert math.pow(9, False) == 1.0
assert math.pow(IntPayload(2**100), FloatPayload(0.5)) == 2.0**50
assert math.pow(-1, 2**100) == 1.0
assert math.pow(2**53 + 1, 1) == 2.0**53
first_overflow = 2**1024 - 2**970
assert math.pow(first_overflow - 1, 1) == 1.7976931348623157e308
for case in (
    (first_overflow, 1, OverflowError),
    (1.0, huge_int, OverflowError),
    (huge_int, 0.0, OverflowError),
    (huge_int, "2", OverflowError),
    ("2", huge_int, TypeError),
    (b"2", 3, TypeError),
):
    error = case[2]
    try:
        math.pow(case[0], case[1])
        assert False
    except error:
        pass
