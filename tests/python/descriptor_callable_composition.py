class RawGetter:
    def __call__(self, descriptor, obj, owner):
        return descriptor, obj, owner

class Descriptor:
    __get__ = RawGetter()

class HasDescriptor:
    x = Descriptor()

obj = HasDescriptor()
binding = obj.x
descriptor = binding[0]
assert binding[1] is obj and binding[2] is HasDescriptor
assert HasDescriptor.x == (descriptor, None, HasDescriptor)
assert getattr(obj, "x") == (descriptor, obj, HasDescriptor)
assert hasattr(obj, "x")


def raw_static_getter(descriptor, obj, owner):
    assert descriptor is static_descriptor
    assert obj is static_receiver
    assert owner is StaticHolder
    return 42

class StaticGetterDescriptor:
    __get__ = staticmethod(raw_static_getter)

static_descriptor = StaticGetterDescriptor()

class StaticHolder:
    x = static_descriptor

static_receiver = StaticHolder()
assert static_receiver.x == 42
assert getattr(static_receiver, "x") == 42

events = []

class FinalCallable:
    def __call__(self, a, /, *, b=0):
        events.append("call")
        return self.base + a + b

final = FinalCallable()
final.base = 36

class CallHook:
    def __get__(self, obj, owner):
        events.append("bind")
        return final

class Target:
    __call__ = CallHook()

target = Target()

class MethodGetter:
    def __get__(self, obj, owner):
        events.append("get")
        return target

class Holder:
    m = MethodGetter()

holder = Holder()

def arg():
    events.append("arg")
    Holder.m = 0
    return 6

assert holder.m(arg()) == 42
assert events == ["get", "arg", "bind", "call"]

Holder.m = MethodGetter()
assert holder.m is target
assert holder.m(4, b=2) == 42
assert holder.m(*[4], **{"b": 2}) == 42
saved = holder.m
assert saved(6) == 42
assert saved(4, b=2) == 42
assert saved(*[4], **{"b": 2}) == 42

# A failed one-shot plan must return to the original call site. Reuse the
# same site with a different signature and check that lookup ran once.
def positional(f):
    return f(6)

def keyword(f):
    return f(4, b=2)

def expanded(f):
    return f(*(4,), **{"b": 2})

class Reject:
    def __call__(self):
        raise AssertionError

accepted = final
for invoke in (positional, keyword, expanded):
    events = []
    final = Reject()
    try:
        invoke(target)
    except TypeError:
        pass
    else:
        raise AssertionError
    assert events == ["bind"]
    final = accepted
    assert invoke(target) == 42
    assert events == ["bind", "bind", "call"]

class Plain:
    __call__ = final

assert Plain()(4, b=2) == 42

def initializer(a, b, c, d, e, f, g, h, *, scale):
    return (a + b + c + d + e + f + g + h) * scale

class Wide:
    __call__ = staticmethod(initializer)

assert Wide()(1, 2, 3, 4, 5, 6, 7, 8, scale=2) == 72

failure = ValueError("call binding failed")

class ReplaceHook:
    def __get__(self, obj, owner):
        owner.__call__ = staticmethod(initializer)
        raise failure

class Replacing:
    __call__ = ReplaceHook()

replacing = Replacing()
try:
    replacing()
except ValueError as raised:
    assert raised is failure
else:
    assert False

assert replacing(1, 2, 3, 4, 5, 6, 7, 8, scale=1) == 36


class StaticString:
    @staticmethod
    def __str__():
        return "static"


class ClassString:
    @classmethod
    def __str__(cls):
        return cls.__name__


class PropertyRepr:
    @property
    def __repr__(self):
        return lambda: "property"


class Render:
    def __call__(self):
        return "callable"


class CallableString:
    __str__ = Render()


assert str(StaticString()) == "static"
assert str(ClassString()) == "ClassString"
assert repr(PropertyRepr()) == "property"
assert str(CallableString()) == "callable"
