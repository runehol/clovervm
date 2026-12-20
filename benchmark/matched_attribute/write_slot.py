class SlotSubject:
    pass


def write(obj, n):
    for i in range(n):
        obj.value = i


def run(n):
    obj = SlotSubject()
    obj.value = -1
    write(obj, n)
    return obj.value + 1
