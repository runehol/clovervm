class Descriptor:
    def __get__(self, obj, owner):
        return obj.stored

    def __set__(self, obj, value):
        obj.stored = value

    def __delete__(self, obj):
        del obj.stored


class DescriptorSubject:
    value = Descriptor()


def reset_and_delete_through_descriptor(obj, n):
    for i in range(n):
        obj.stored = i
        del obj.value
    return -1 if hasattr(obj, "stored") else n


def run(n):
    return reset_and_delete_through_descriptor(DescriptorSubject(), n)
