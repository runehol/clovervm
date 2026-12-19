import gc
import sys
import weakref
from gc import collect

assert "gc" in sys.builtin_module_names
assert collect is gc.collect
assert collect.__module__ == "gc"


class Node:
    pass


def make_cycle():
    node = Node()
    node.next = node
    return weakref.ref(node)


live = Node()
alias = weakref.ref(live)
dead = make_cycle()
assert gc.collect() == 0
assert dead() is None
assert alias() is live

for generation in (0, 1, 2, 3, 1 << 120, False, True):
    dead = make_cycle()
    assert collect(generation=generation) == 0
    assert dead() is None
    assert alias() is live

assert collect(-1) == 0
assert collect(-(1 << 120)) == 0


class Generation(int):
    def __lt__(self, other):
        raise AssertionError


assert collect(Generation(2)) == 0
dead = make_cycle()
assert collect(Generation(0)) == 0
assert dead() is None
assert alias() is live


def rejects(operation):
    try:
        operation()
    except TypeError:
        return
    assert False


rejects(lambda: collect(None))
rejects(lambda: collect(1.5))
rejects(lambda: collect("0"))
rejects(lambda: collect(0, 1))
rejects(lambda: collect(0, generation=1))
rejects(lambda: collect(other=1))
