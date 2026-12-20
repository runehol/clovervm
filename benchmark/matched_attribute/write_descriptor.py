class Descriptor:
    def __get__(self, obj, owner):
        return obj.stored

    def __set__(self, obj, value):
        obj.stored = value

    def __delete__(self, obj):
        del obj.stored


class DescriptorSubject:
    value = Descriptor()


def write(obj, n):
    for i in range(n):
        obj.value = i


def run(n):
    obj = DescriptorSubject()
    obj.stored = -1
    write(obj, n)
    return obj.stored + 1
