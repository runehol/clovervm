from gc import collect
from itertools import tee
from sys import implementation, maxsize
from weakref import ref


# CPython reacquires the iterator returned by the argument's __iter__.
if implementation.name == "cpython":
    DIRECT_ITER_EVENTS = ["iter", "iter"]
    WRAPPED_ITER_EVENTS = ["iter"]
else:
    DIRECT_ITER_EVENTS = ["iter"]
    WRAPPED_ITER_EVENTS = []


def raises(kind, function, /, *args, **kwargs):
    try:
        function(*args, **kwargs)
    except kind as error:
        return error
    raise AssertionError("expected exception")


class Source:
    def __init__(self, items):
        self.items = iter(items)
        self.events = []

    def __iter__(self):
        self.events.append("iter")
        return self

    def __next__(self):
        self.events.append("next")
        item = next(self.items)
        if isinstance(item, Exception):
            raise item
        return item


class Iterable:
    def __init__(self, iterator):
        self.iterator = iterator
        self.calls = 0

    def __iter__(self):
        self.calls += 1
        return self.iterator


class FailingIterator:
    def __iter__(self):
        raise LookupError("acquisition failed")

    def __next__(self):
        return 7


class IntSubclass(int):
    pass


def test_creation():
    source = Source([1, 2])
    assert tee(source, 0) == ()
    assert tee(None, False) == ()
    raises(TypeError, tee)
    raises(TypeError, tee, None)
    raises(TypeError, tee, [], 1, 2)
    raises(TypeError, tee, iterable=[])
    raises(TypeError, tee, [], n=0)
    raises(TypeError, tee, source, 0.0)
    raises(ValueError, tee, source, -(2**63))
    raises(OverflowError, tee, source, -(2**63) - 1)
    raises(OverflowError, tee, source, 2**63)
    raises(MemoryError, tee, source, 2**62)
    if maxsize < 2**60 - 5:
        raises(MemoryError, tee, FailingIterator(), maxsize + 1)
    assert source.events == []
    assert len(tee(source, True)) == 1
    assert len(tee(source, IntSubclass(3))) == 3
    acquired = DIRECT_ITER_EVENTS + DIRECT_ITER_EVENTS
    assert source.events == acquired

    wrapper = Iterable(source)
    forks = tee(wrapper)
    assert wrapper.calls == 1
    acquired += WRAPPED_ITER_EVENTS
    assert source.events == acquired
    assert iter(forks[0]) is forks[0]
    assert next(forks[0]) == 1
    assert next(forks[1]) == 1
    assert source.events == acquired + ["next"]

    bad = FailingIterator()
    assert raises(LookupError, tee, bad).args == ("acquisition failed",)
    wrapped = Iterable(bad)
    if implementation.name == "cpython":
        assert raises(LookupError, tee, wrapped).args == ("acquisition failed",)
    else:
        assert next(tee(wrapped, 1)[0]) == 7
    assert wrapped.calls == 1


def nested_forks():
    token = object()
    source = Source([None, token, 3, 4])
    forks = tee(source)
    lead = forks[0]
    lag = forks[1]
    assert next(lead) is None
    wrapper = Iterable(lead)
    nested = tee(wrapper)
    assert wrapper.calls == 1
    assert nested[0] is not lead and nested[0] is not nested[1]
    assert next(nested[0]) is token
    assert next(lead) is token
    assert next(nested[1]) is token
    assert next(lag) is None
    assert next(lag) is token
    assert next(nested[0]) == 3
    assert next(nested[1]) == 3
    assert next(lead) == 3
    assert next(lag) == 3
    assert source.events == DIRECT_ITER_EVENTS + ["next", "next", "next"]

    return ref(lead), nested


def test_nested_lifetime():
    # End the creating frame so dead temporary slots cannot retain the parent.
    forked = nested_forks()
    parent = forked[0]
    nested = forked[1]
    collect()
    assert parent() is None
    assert next(nested[0]) == 4
    assert next(nested[1]) == 4


def test_failures():
    fault = ValueError("source failed")
    source = Source([fault, 1, StopIteration("pause"), 2])
    forks = tee(source)
    first = forks[0]
    second = forks[1]
    assert raises(ValueError, next, first) is fault
    assert next(second) == 1
    assert next(first) == 1
    assert raises(StopIteration, next, second).args == ()
    assert next(first) == 2
    assert next(second) == 2
    assert next(first, "empty") == "empty"
    raises(StopIteration, next, second)
    assert source.events == DIRECT_ITER_EVENTS + [
        "next", "next", "next", "next", "next", "next"
    ]


class ReentrantSource:
    def __init__(self):
        self.position = 0
        self.probe = False

    def __iter__(self):
        return self

    def __next__(self):
        position = self.position
        self.position += 1
        if self.probe:
            self.probe = False
            assert next(self.lag) == position - 1
            raises(RuntimeError, next, self.lag)
            # A failed reentrant call on the same cursor must also leave its
            # position ready for the next pull.
            return next(self.lead)
        return position


def test_reentry(prefix_length):
    source = ReentrantSource()
    forks = tee(source)
    lead = forks[0]
    lag = forks[1]
    source.lead = lead
    source.lag = lag
    for i in range(prefix_length - 1):
        assert next(lead) == i
        assert next(lag) == i
    assert next(lead) == prefix_length - 1
    source.probe = True
    raises(RuntimeError, next, lead)
    assert next(lag) == prefix_length + 1
    assert next(lead) == prefix_length + 1


class Payload:
    pass


class Fresh:
    def __iter__(self):
        return self

    def __next__(self):
        return Payload()


def test_lifetime(drop_lagging):
    forks = tee(Fresh())
    lead = forks[0]
    lag = forks[1]
    forks = None
    oldest = ref(next(lead))
    for i in range(128):
        next(lead)
    collect()
    assert oldest() is not None

    if drop_lagging:
        lag = None
    else:
        for i in range(129):
            next(lag)
    collect()
    assert oldest() is None


test_creation()
test_nested_lifetime()
test_failures()
test_reentry(1)
test_reentry(57)  # CPython's block boundary.
test_lifetime(False)
test_lifetime(True)
