events = []
needle = object()
failure = AttributeError("iterator hook failed")
mode = "missing"


class Iterator:
    exhausted = False

    def __iter__(self):
        assert False

    def __next__(self):
        events.append("next")
        if self.exhausted:
            raise StopIteration
        self.exhausted = True
        return needle


class Acquire:
    def __call__(self):
        events.append("call")
        if mode == "broken":
            raise failure
        return Iterator()


class IterHook:
    def __get__(self, obj, owner):
        assert obj is container
        events.append("bind")
        if mode == "missing":
            raise failure
        return Acquire()


class Container:
    __iter__ = IterHook()

    def __getitem__(self, index):
        assert index == 0
        events.append("index")
        return needle


container = Container()


def search():
    return needle in container


assert search()
assert events == ["bind", "index"]

events.clear()
mode = "available"
assert search()
assert events == ["bind", "call", "next"]

events.clear()
assert object() not in container
assert events == ["bind", "call", "next", "next"]

events.clear()
mode = "broken"
try:
    search()
except AttributeError as caught:
    assert caught is failure
else:
    assert False
assert events == ["bind", "call"]

events.clear()
mode = "missing"
assert search()
assert events == ["bind", "index"]


class IdentityOnly:
    def __eq__(self, other):
        raise AssertionError("membership compared an item to itself")


events.clear()
needle = IdentityOnly()
mode = "available"
assert search()
assert events == ["bind", "call", "next"]
