class SlotSubject:
    pass


def run(n):
    obj = SlotSubject()
    for i in range(n):
        obj.value = i
        del obj.value
    return -1 if hasattr(obj, "value") else n
