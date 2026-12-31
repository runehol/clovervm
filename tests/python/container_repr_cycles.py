# Only containers on the current repr path are recursive.
items = []
items.append(items)
assert repr(items) == "[[...]]"
assert str(items) == "[[...]]"

mapping = {}
mapping["self"] = mapping
assert repr(mapping) == "{'self': {...}}"
assert str(mapping) == "{'self': {...}}"

child = []
pair = (child,)
child.append(pair)
assert repr(pair) == "([(...)],)"
assert repr(child) == "[([...],)]"
assert repr([pair, pair]) == "[([(...)],), ([(...)],)]"


class FailsOnce:
    def __init__(self):
        self.fail = True

    def __repr__(self):
        if self.fail:
            self.fail = False
            raise ValueError("first call")
        return "ok"


# An exception must unwind the entire path, including the outer containers.
outer = [{"key": (FailsOnce(),)}]
try:
    repr(outer)
except ValueError:
    pass
else:
    raise AssertionError("element repr should have raised")
assert repr(outer) == "[{'key': (ok,)}]"
