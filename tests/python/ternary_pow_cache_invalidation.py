def reflected(other, modulus):
    assert other is left
    assert modulus == 7
    return "reflected"

class Hook:
    def __get__(self, obj, owner):
        return reflected

class Left:
    def __pow__(self, other, modulus):
        return "normal"

class Right(Left):
    pass

left = Left()
right = Right()
for _ in range(2):
    assert pow(left, right, 7) == "normal"

Right.__rpow__ = Hook()
assert pow(left, right, 7) == "reflected"
