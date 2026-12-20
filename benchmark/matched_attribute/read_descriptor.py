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


def run(n):
    obj = DescriptorSubject()
    obj.stored = 1
    return read(obj, n)
