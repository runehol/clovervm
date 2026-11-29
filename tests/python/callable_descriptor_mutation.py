events = []


class Setter:
    def __call__(self, obj, value):
        events.append(("set", obj, value))
        obj.saved = value


class Deleter:
    def __call__(self, obj):
        events.append(("delete", obj))
        del obj.saved


class Direct:
    __set__ = Setter()
    __delete__ = Deleter()


class Hook:
    def __init__(self, target):
        self.target = target

    def __get__(self, obj, owner):
        assert obj is descriptor
        assert owner is Indirect
        events.append("bind")
        return self.target


class Indirect:
    __set__ = Hook(Setter())
    __delete__ = Hook(Deleter())


descriptor = Indirect()


class DirectHolder:
    x = Direct()


class IndirectHolder:
    x = descriptor


def mutate(obj, value):
    obj.x = value
    assert obj.saved is value
    del obj.x
    assert not hasattr(obj, "saved")


def mutate_by_name(obj, value):
    setattr(obj, "x", value)
    assert obj.saved is value
    delattr(obj, "x")
    assert not hasattr(obj, "saved")


for operation in (mutate, mutate_by_name):
    value = object()
    direct = DirectHolder()
    indirect = IndirectHolder()
    events.clear()
    operation(direct, value)
    operation(indirect, value)
    assert events == [
        ("set", direct, value), ("delete", direct),
        "bind", ("set", indirect, value), "bind", ("delete", indirect),
    ]


binding_failure = AttributeError("mutation binding failed")
call_failure = ValueError("mutation call failed")


class FailingBinding:
    def __get__(self, obj, owner):
        raise binding_failure


class FailingCall:
    def __call__(self, obj, value):
        raise call_failure


class FailingDescriptor:
    __set__ = FailingCall()
    __delete__ = FailingBinding()


class FailingHolder:
    x = FailingDescriptor()


failing = FailingHolder()
try:
    failing.x = 7
except ValueError as caught:
    assert caught is call_failure
else:
    assert False

try:
    del failing.x
except AttributeError as caught:
    assert caught is binding_failure
else:
    assert False
