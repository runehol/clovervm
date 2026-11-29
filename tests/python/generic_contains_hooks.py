events = []
enabled = False
needle = object()


class Contains:
    def __call__(self, item):
        assert item is needle
        events.append("contains")
        return False


class Hook:
    def __get__(self, obj, owner):
        assert obj.__class__ is owner
        events.append("bind")
        if not enabled:
            raise AttributeError("unavailable")
        return Contains()


class IndexFallback:
    __contains__ = Hook()

    def __getitem__(self, index):
        assert index == 0
        events.append("index")
        return needle


class IterFallback(IndexFallback):
    def __iter__(self):
        events.append("iter")
        return iter((needle,))


def search(container):
    return needle in container


def search_not(container):
    return needle not in container


for case in ((IndexFallback, "index"), (IterFallback, "iter")):
    container = case[0]()
    events.clear()
    enabled = False
    assert search(container) is True
    enabled = True
    assert search(container) is False
    assert search_not(container) is True
    assert events == ["bind", case[1], "bind", "contains", "bind", "contains"]


failure = AttributeError("from the hook body")


class Failing:
    def __call__(self, item):
        assert item is needle
        raise failure


class FailingContains(IterFallback):
    __contains__ = Failing()


class DisabledContains(IterFallback):
    __contains__ = None


events.clear()
try:
    search(FailingContains())
except AttributeError as caught:
    assert caught is failure
else:
    assert False

try:
    search(DisabledContains())
except TypeError:
    pass
else:
    assert False
assert events == []
