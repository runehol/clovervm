class SlotSubject:
    pass


def read(obj, n):
    total = 0
    for i in range(n):
        total += obj.value
    return total


def run(n):
    obj = SlotSubject()
    obj.value = 1
    return read(obj, n)
