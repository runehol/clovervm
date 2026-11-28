# Operator callbacks may bind and call Python before walking the next row.
class Callable:
    def __init__(self, target):
        self.target = target

    @property
    def __call__(self):
        return self.target


class Descriptor:
    def __init__(self, target):
        self.target = target

    def __get__(self, obj, owner):
        obj.binds += 1
        return Callable(self.target)


def unary():
    return NotImplemented


def getitem(key):
    assert key == 42
    return NotImplemented


def setitem(key, value):
    events.append((key, value))
    return NotImplemented


def delitem(key):
    events.append(key)


events = []


class Direct:
    binds = 0
    __neg__ = Descriptor(unary)
    __getitem__ = Descriptor(getitem)
    __setitem__ = Descriptor(setitem)
    __delitem__ = Callable(delitem)


def exercise_direct(obj):
    assert -obj is NotImplemented
    assert obj[42] is NotImplemented
    obj[42] = 43
    del obj[42]


direct = Direct()
exercise_direct(direct)
exercise_direct(direct)
assert direct.binds == 6
assert events == [(42, 43), 42, (42, 43), 42]


def add(left, right):
    return left + right


def decline(other):
    events.append(other)
    Right.__radd__ = replacement
    return NotImplemented


def replacement(self, other):
    assert other is left
    return 23


class Left:
    binds = 0
    __add__ = Descriptor(decline)


class Right:
    def __radd__(self, other):
        assert False


left = Left()
right = Right()
events.clear()
assert add(left, right) == 23
assert add(left, right) == 23
assert left.binds == 2
assert events == [right, right]


class Plain:
    def __pow__(self, other, modulus):
        events.append(modulus)
        return NotImplemented


def reflected_power(other, modulus):
    assert other is plain
    assert modulus is marker
    return 31


class Power:
    binds = 0
    __rpow__ = Descriptor(reflected_power)


plain = Plain()
power = Power()
marker = object()
events.clear()
assert pow(plain, power, marker) == 31
assert events == [marker]
assert power.binds == 1


class MissingHook(AttributeError):
    pass


failure = MissingHook("operator hook")


class FailingDescriptor:
    def __get__(self, obj, owner):
        raise failure


class MissingLeft:
    __add__ = FailingDescriptor()
    __eq__ = FailingDescriptor()
    __getitem__ = FailingDescriptor()


class Reflected:
    def __radd__(self, other):
        return 48


missing = MissingLeft()
assert add(missing, Reflected()) == 48
assert missing == missing
try:
    missing[0]
except MissingHook as exc:
    assert exc is failure
else:
    assert False


class InPlace:
    __iadd__ = FailingDescriptor()

    def __add__(self, other):
        assert False


value = InPlace()
try:
    value += 1
except MissingHook as exc:
    assert exc is failure
else:
    assert False


def fail_call(other):
    raise failure


class CallFailure:
    binds = 0
    __add__ = Descriptor(fail_call)


broken = CallFailure()
try:
    add(broken, Reflected())
except MissingHook as exc:
    assert exc is failure
else:
    assert False
assert broken.binds == 1
