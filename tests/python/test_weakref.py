import weakref
from weakref import ReferenceType, ref


def raises(error, operation):
    try:
        operation()
    except error:
        return
    assert False


class Target:
    def __init__(self):
        self.hash_calls = 0

    def __eq__(self, other):
        return 17

    def __ne__(self, other):
        return 23

    def __hash__(self):
        self.hash_calls += 1
        if self.hash_calls == 1:
            raise ValueError
        return 42


a = Target()
b = Target()
r = ref(a)
s = ReferenceType(a, None)
t = ref(b)
assert weakref.ref is ReferenceType
assert isinstance(r, ReferenceType)
assert r is not s
assert r() is a and s() is a
assert r.__callback__ is None
assert (r == r) == 17
assert (r == t) == 17
assert (r != s) == 23
assert r.__eq__(a) is NotImplemented
assert r.__ne__(a) is NotImplemented
raises(ValueError, lambda: hash(r))
assert hash(r) == 42
assert hash(r) == 42
assert a.hash_calls == 2
raises(TypeError, lambda: ref())
raises(TypeError, lambda: ref(a, None, None))
raises(TypeError, lambda: ref(a, callback=None))
raises(TypeError, lambda: r(a))
raises(TypeError, lambda: ReferenceType.__call__(a))
raises(TypeError, lambda: ReferenceType.__hash__(a))
raises(TypeError, lambda: ReferenceType.__eq__(a, r))
raises(NotImplementedError, lambda: ref(a, lambda x: None))
raises(NotImplementedError, lambda: ref(a, 0))
for unsupported in (None, 1, "x", [], {}, (), object(), Target, r):
    raises(TypeError, lambda: ref(unsupported))


def change_callback():
    r.__callback__ = None


raises(AttributeError, change_callback)
