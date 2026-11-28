events = []


class Callable:
    def __init__(self, target):
        self.target = target

    @property
    def __call__(self):
        events.append("bind call")
        return self.target


class Hook:
    def __init__(self, target):
        self.target = target

    def __get__(self, obj, owner):
        assert obj.__class__ is owner
        events.append("bind hook")
        return Callable(self.target)


def length():
    return 7


def representation():
    return "generic repr"


class Sized:
    __len__ = Hook(length)
    __repr__ = Callable(representation)


obj = Sized()
obj.__len__ = 99
assert len(obj) == 7
assert repr(obj) == "generic repr"
assert events == ["bind hook", "bind call", "bind call"]


failure = AttributeError("binding failed")


class Raises:
    def __get__(self, obj, owner):
        raise failure


class BadLength:
    __len__ = Raises()


try:
    len(BadLength())
except AttributeError as caught:
    assert caught is failure
else:
    assert False


def iterate():
    return iter((1, 2))


class Iterable:
    __iter__ = Hook(iterate)


iterator = iter(Iterable())
assert next(iterator) == 1
assert 2 in Iterable()


def enter():
    return "entered"


def exit_scope(exc_type, exc, tb):
    assert exc_type is None and exc is None and tb is None
    events.append("exit")


class Manager:
    __enter__ = Callable(enter)
    __exit__ = Hook(exit_scope)


events.clear()
with Manager() as value:
    assert value == "entered"
assert events.count("bind call") == 2
assert events.count("bind hook") == 1
assert events[-1] == "exit"
