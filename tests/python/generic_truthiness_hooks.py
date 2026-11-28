events = []
enabled = False


class BoolHook:
    def __get__(self, obj, owner):
        events.append("bind bool")
        if not enabled:
            raise AttributeError("unavailable")
        return self.yes

    def yes(self):
        events.append("call bool")
        return True


class Conditional:
    __bool__ = BoolHook()

    def __len__(self):
        events.append("call len")
        return 0


def check(value):
    return bool(value)


def negate(value):
    return not value


def and_value(value, other):
    return value and other


def or_value(value, other):
    return value or other


obj = Conditional()
marker = object()
assert check(obj) is False
enabled = True
assert check(obj) is True
assert events == ["bind bool", "call len", "bind bool", "call bool"]
assert negate(obj) is False
assert and_value(obj, marker) is marker
assert or_value(obj, marker) is obj
enabled = False
assert negate(obj) is True
assert and_value(obj, marker) is obj
assert or_value(obj, marker) is marker


class FallbackTrue:
    __bool__ = BoolHook()


assert check(FallbackTrue()) is True


class ReturnValue:
    def __init__(self, value):
        self.value = value

    def __call__(self):
        return self.value


class Sized:
    __len__ = ReturnValue(2)


assert check(Sized()) is True
Sized.__len__ = ReturnValue(0)
assert check(Sized()) is False


class InvalidBool(Conditional):
    __bool__ = ReturnValue(NotImplemented)


class InvalidLength:
    __len__ = ReturnValue(-1)


def expect_error(error_type, value):
    try:
        check(value)
    except error_type:
        return
    assert False


expect_error(TypeError, InvalidBool())
expect_error(ValueError, InvalidLength())

failure = AttributeError("during the callback")


class RaisesOnCall:
    def __call__(self):
        raise failure


class RaisesOnBinding:
    def __get__(self, obj, owner):
        raise failure


class BrokenBool(Conditional):
    __bool__ = RaisesOnCall()


class BrokenLen:
    __len__ = RaisesOnBinding()


events.clear()
for value in (BrokenBool(), BrokenLen()):
    try:
        check(value)
    except AttributeError as caught:
        assert caught is failure
    else:
        assert False
assert events == []
