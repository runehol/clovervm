# Two successive equality calls must preserve the enclosing loop frame.
class Item:
    def __eq__(self, other):
        return False


values = [Item(), Item()]
needle = Item()


def run(n):
    count = 0
    for i in range(n):
        if needle in values:
            count += 1
    return count


assert run(2) == 0
values = (Item(), Item())
assert run(2) == 0
