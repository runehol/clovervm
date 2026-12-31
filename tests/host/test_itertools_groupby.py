"""Check managed groupby against CPython 3.14.10."""
import importlib.util
import itertools
from pathlib import Path
import sys


if sys.implementation.name != "cpython" or sys.version_info[:3] != (3, 14, 10):
    raise RuntimeError("groupby differential requires CPython 3.14.10")

root = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("clover_itertools", root / "stdlib/itertools.py")
managed = importlib.util.module_from_spec(spec)
spec.loader.exec_module(managed)
shared_path = root / "tests/python/itertools_groupby.py"
shared = compile(shared_path.read_text(), str(shared_path), "exec")
exec(shared, {})
sys.modules["itertools"] = managed
try:
    managed_tests = {}
    exec(shared, managed_tests)
    managed_tests["test_reentrant_advancement"]()
finally:
    sys.modules["itertools"] = itertools


def observe(factory, items, actions):
    events = []

    def source():
        for item in items:
            events.append(("pull", item))
            yield item
        events.append("end")

    def key(item):
        events.append(("key", item))
        return item[0]

    parent = factory(source(), key)
    groups = []
    for action in actions:
        if action == "parent":
            result = next(parent, None)
            if result is None:
                events.append("parent end")
            else:
                group_key, group = result
                events.append(("group", group_key))
                groups.append(group)
        elif groups:
            group = groups[0] if action == "first" else groups[-1]
            events.append((action, next(group, None)))
    return events


cases = 0
for items in ([], ["a0"], ["a0", "a1", "b0", "a2"], ["a0", "b0", "b1", "b2"]):
    for actions in itertools.product(("parent", "first", "latest"), repeat=6):
        actual = observe(managed.groupby, items, actions)
        expected = observe(itertools.groupby, items, actions)
        assert actual == expected, (items, actions, actual, expected)
        cases += 1
print(f"groupby matches CPython in {cases} interleaving cases")
