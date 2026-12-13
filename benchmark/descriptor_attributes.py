class SlotSubject:
    pass


class PropertySubject:
    def read_value(self):
        return self.stored

    def write_value(self, value):
        self.stored = value

    def delete_value(self):
        del self.stored

    value = property(read_value, write_value, delete_value)


class Descriptor:
    def __get__(self, obj, owner):
        return obj.stored

    def __set__(self, obj, value):
        obj.stored = value

    def __delete__(self, obj):
        del obj.stored


class DescriptorSubject:
    value = Descriptor()


def read(obj, n):
    total = 0
    for i in range(n):
        total += obj.value
    return total


def read_slot(n):
    obj = SlotSubject()
    obj.value = 1
    return read(obj, n)


def read_property(n):
    obj = PropertySubject()
    obj.stored = 1
    return read(obj, n)


def read_descriptor(n):
    obj = DescriptorSubject()
    obj.stored = 1
    return read(obj, n)


def write(obj, n):
    for i in range(n):
        obj.value = i


def write_slot(n):
    obj = SlotSubject()
    obj.value = -1
    write(obj, n)
    return obj.value + 1


def write_property(n):
    obj = PropertySubject()
    obj.stored = -1
    write(obj, n)
    return obj.stored + 1


def write_descriptor(n):
    obj = DescriptorSubject()
    obj.stored = -1
    write(obj, n)
    return obj.stored + 1


def reset_and_delete_slot(n):
    obj = SlotSubject()
    for i in range(n):
        obj.value = i
        del obj.value
    return -1 if hasattr(obj, "value") else n


def reset_and_delete_through_descriptor(obj, n):
    for i in range(n):
        obj.stored = i
        del obj.value
    return -1 if hasattr(obj, "stored") else n


def reset_and_delete_property(n):
    return reset_and_delete_through_descriptor(PropertySubject(), n)


def reset_and_delete_descriptor(n):
    return reset_and_delete_through_descriptor(DescriptorSubject(), n)


def increment(value):
    return value + 1


class CallHook:
    def __get__(self, obj, owner):
        return increment


class CallSubject:
    __call__ = CallHook()


def call_descriptor(n):
    target = CallSubject()
    value = 0
    for i in range(n):
        value = target(value)
    return value


class Setter:
    def __call__(self, obj, value):
        obj.stored = value


class Deleter:
    def __call__(self, obj):
        del obj.stored


class CallableDescriptor:
    __set__ = Setter()
    __delete__ = Deleter()


class CallableSubject:
    value = CallableDescriptor()


def write_callable_descriptor(n):
    obj = CallableSubject()
    obj.stored = -1
    write(obj, n)
    return obj.stored + 1


def reset_and_delete_callable_descriptor(n):
    return reset_and_delete_through_descriptor(CallableSubject(), n)


class OperatorHook:
    def __init__(self, fn):
        self.fn = fn

    def __get__(self, obj, owner):
        return self.fn


def one():
    return 1


def store(key, value):
    key.stored = value


class Operand:
    __neg__ = OperatorHook(one)
    __add__ = OperatorHook(increment)
    __setitem__ = OperatorHook(store)


class Left:
    def __add__(self, other):
        return NotImplemented


def reflected(left):
    return 1


class Right:
    __radd__ = OperatorHook(reflected)


def operator_unary(n):
    obj = Operand()
    total = 0
    for i in range(n):
        total += -obj
    return total


def operator_binary(n):
    obj = Operand()
    value = 0
    for i in range(n):
        value = obj + value
    return value


def operator_reflected(n):
    left = Left()
    right = Right()
    total = 0
    for i in range(n):
        total += left + right
    return total


def operator_setitem(n):
    obj = Operand()
    key = SlotSubject()
    key.stored = -1
    for i in range(n):
        obj[key] = i
    return key.stored + 1


def acquire_iterator():
    return iter((1,))


class MembershipContainer:
    __iter__ = OperatorHook(acquire_iterator)


def operator_membership(n):
    container = MembershipContainer()
    hits = 0
    for i in range(n):
        if 1 in container:
            hits += 1
    return hits
