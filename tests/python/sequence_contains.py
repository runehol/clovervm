def contains(container, needle):
    return needle in container


events = []


class Result:
    def __bool__(self):
        events.append("truth")
        return True


class Element:
    def __eq__(self, other):
        events.append("element")
        return NotImplemented


class Needle:
    def __eq__(self, other):
        events.append("needle")
        return Result()


class Derived(Element):
    def __eq__(self, other):
        events.append("derived")
        return Result()


failure = StopIteration()


class Failing:
    def __eq__(self, other):
        raise failure


class BadTruth:
    def __eq__(self, other):
        return self

    def __bool__(self):
        raise failure


for base in (list, tuple):
    assert not base().__contains__(None)
    values = base([False, 1, None, ..., -2])
    assert contains(values, 0)
    assert contains(values, True)
    assert contains(values, None)
    assert contains(values, ...)
    assert not contains(values, NotImplemented)
    assert not contains(values, 2)
    assert base.__contains__(values, -2) is True
    assert values.__contains__(3) is False
    try:
        base.__contains__(42, 1)
        assert False
    except TypeError:
        pass
    try:
        values.__contains__()
        assert False
    except TypeError:
        pass

    item = Element()
    values = base([item, Failing()])
    events.clear()
    assert contains(values, item)
    assert events == []
    assert values.__contains__(Needle()) is True
    assert events == ["element", "needle", "truth"]
    events.clear()
    assert contains(values, Derived())
    assert events == ["derived", "truth"]

    for bad in (Failing(), BadTruth()):
        try:
            contains(base([bad, item]), item)
            assert False
        except StopIteration as exc:
            assert exc is failure


def forbidden(self, *args):
    raise AssertionError


class L(list):
    __iter__ = forbidden
    __getitem__ = forbidden
    __len__ = forbidden


class T(tuple):
    __iter__ = forbidden
    __getitem__ = forbidden
    __len__ = forbidden


class RaisingElement:
    def __eq__(self, other):
        raise self.error


def check_equality_exception(sequence):
    error = ValueError("membership")
    bad = RaisingElement()
    bad.error = error
    needle = Needle()
    values = sequence([bad, needle])
    # Repeat each call at the same site before checking recovery.
    for i in range(2):
        try:
            needle in values
            assert False
        except ValueError as exc:
            assert exc is error
        assert bad in values
        try:
            values.__contains__(needle)
            assert False
        except ValueError as exc:
            assert exc is error
        assert values.__contains__(bad) is True


for sequence in (list, tuple, L, T):
    check_equality_exception(sequence)


def override(self, needle):
    return 0


for pair in ((L, list), (T, tuple)):
    subtype = pair[0]
    base = pair[1]
    values = subtype([1])
    assert contains(values, 1)
    assert contains(values, 1)
    subtype.__contains__ = override
    assert not contains(values, 1)
    assert base.__contains__(values, 1) is True


class Mutator:
    def __eq__(self, other):
        assert contains((0, 1), True)
        if action == "grow":
            for i in range(20):
                items.append(i)
            items.append(other)
        elif action == "clear":
            items.clear()
        elif action == "shift":
            items.pop(0)
        else:
            items[1] = other
        return False


for action in ("grow", "clear", "shift", "replace"):
    target = Element()
    items = [Mutator(), target if action in ("clear", "shift") else None]
    assert contains(items, target) == (action in ("grow", "replace"))


# A false truth callback may drop the last external reference to the
# container. Continue through its relocated payload and find the needle.
class DropOwner:
    def __eq__(self, other):
        return self

    def __bool__(self):
        owners.clear()
        assert contains([1], True)
        return False


for base in (list, tuple):
    owners = [base([DropOwner(), target])]
    assert target in owners[0]
    assert owners == []
