import sys
from itertools import groupby


def raises(kind, function, /, *args, **kwargs):
    try:
        function(*args, **kwargs)
    except kind as error:
        return error
    raise AssertionError("expected exception")


class Source:
    def __init__(self, items, events):
        self.items = iter(items)
        self.events = events

    def __iter__(self):
        self.events.append("iter")
        return self

    def __next__(self):
        self.events.append("pull")
        item = next(self.items)
        if isinstance(item, BaseException):
            raise item
        return item


def test_construction_and_interleaving():
    events = []

    def key(item):
        events.append(("key", item))
        return item[0]

    source = Source(["a0", "a1", "b0", "a2"], events)
    groups = groupby(iterable=source, key=key)
    assert iter(groups) is groups
    assert events == ["iter"]
    pair = next(groups)
    k = pair[0]
    first = pair[1]
    assert k == "a" and iter(first) is first
    assert events == ["iter", "pull", ("key", "a0")]
    assert next(first) == "a0"
    assert len(events) == 3

    pair = next(groups)
    k = pair[0]
    second = pair[1]
    assert k == "b"
    assert events[3:] == ["pull", ("key", "a1"), "pull", ("key", "b0")]
    assert next(first, None) is None
    assert next(second) == "b0"
    pair = next(groups)
    k = pair[0]
    third = pair[1]
    assert k == "a"
    assert next(first, None) is None and next(second, None) is None
    assert events[7:] == ["pull", ("key", "a2")]
    del groups
    assert next(third) == "a2"
    assert next(third, None) is None

    assert list(groupby([], key=7)) == []
    raises(TypeError, groupby)
    raises(TypeError, groupby, None)
    raises(TypeError, groupby, [], iterable=[])
    raises(TypeError, groupby, [], bad=None)
    raises(TypeError, groupby, [], None, None)
    invalid_key = groupby([None], 7)
    raises(TypeError, next, invalid_key)
    raises(StopIteration, next, invalid_key)

    groups = groupby([None, None, [1], [1], None], None)
    pair = next(groups)
    k = pair[0]
    child = pair[1]
    assert k is None and list(child) == [None, None]
    pair = next(groups)
    k = pair[0]
    child = pair[1]
    assert k == [1] and list(child) == [[1], [1]]
    pair = next(groups)
    k = pair[0]
    child = pair[1]
    assert k is None and list(child) == [None]
    raises(StopIteration, next, groups)


def test_nested_grouping():
    outer = groupby(["aa0", "aa1", "ab0", "ba0"], lambda item: item[0])
    pair = next(outer)
    k = pair[0]
    a = pair[1]
    assert k == "a"
    inner = groupby(a, lambda item: item[1])
    pair = next(inner)
    k = pair[0]
    child = pair[1]
    assert k == "a" and list(child) == ["aa0", "aa1"]
    pair = next(inner)
    k = pair[0]
    child = pair[1]
    assert k == "b" and list(child) == ["ab0"]
    raises(StopIteration, next, inner)
    pair = next(outer)
    k = pair[0]
    child = pair[1]
    assert k == "b" and list(child) == ["ba0"]


class Verdict:
    def __init__(self, events, results):
        self.events = events
        self.results = iter(results)

    def __bool__(self):
        self.events.append("truth")
        result = next(self.results)
        if isinstance(result, BaseException):
            raise result
        return result


class TargetKey:
    def __init__(self, events, verdict):
        self.events = events
        self.verdict = verdict

    def __eq__(self, other):
        self.events.append("target eq")
        return NotImplemented

    def __ne__(self, other):
        raise AssertionError("groupby used inequality")


class CandidateKey:
    def __eq__(self, other):
        other.events.append("candidate eq")
        return other.verdict


def test_comparison_and_retry():
    events = []
    error = ValueError("truth")
    verdict = Verdict(events, [error, False, True])
    target = TargetKey(events, verdict)
    candidate = CandidateKey()
    groups = groupby(Source([target, target, candidate], events))
    pair = next(groups)
    k = pair[0]
    child = pair[1]
    assert k is target
    assert next(child) is target and next(child) is target
    assert events == ["iter", "pull", "pull"]

    assert raises(ValueError, next, child) is error
    assert next(child, None) is None
    assert next(child) is candidate
    comparison = ["target eq", "candidate eq", "truth"]
    assert events[3:] == ["pull"] + comparison * 3


class FailingKey:
    def __init__(self, error):
        self.error = error
        self.calls = 0

    def __eq__(self, other):
        self.calls += 1
        if self.calls == 1:
            raise self.error
        return False


def test_parent_failure_invalidates_child():
    error = LookupError("equality")
    first = FailingKey(error)
    second = object()
    groups = groupby([first, second])
    child = next(groups)[1]
    assert raises(LookupError, next, groups) is error
    raises(StopIteration, next, child)
    pair = next(groups)
    k = pair[0]
    child = pair[1]
    assert first.calls == 2
    assert k is second and next(child) is second


def test_source_and_key_failures():
    events = []
    key_error = ValueError("key")
    source_error = LookupError("source")
    key_stop = StopIteration("key")
    pause = StopIteration("source")

    def key(item):
        events.append(("key", item))
        if item == "bad":
            raise key_error
        if item == "pause":
            raise key_stop
        return item[0]

    items = ["a0", "bad", source_error, "pause", pause, "a1", pause, "b0"]
    groups = groupby(Source(items, events), key)
    child = next(groups)[1]
    assert next(child) == "a0"
    assert raises(ValueError, next, child) is key_error
    assert raises(LookupError, next, child) is source_error
    assert raises(StopIteration, next, child) is key_stop
    assert raises(StopIteration, next, child).args == ()
    assert next(child) == "a1"
    assert raises(StopIteration, next, groups).args == ()
    assert next(child, None) is None
    pair = next(groups)
    k = pair[0]
    child = pair[1]
    assert k == "b" and next(child) == "b0"
    raises(StopIteration, next, groups)
    raises(StopIteration, next, groups)
    assert events == [
        "iter", "pull", ("key", "a0"), "pull", ("key", "bad"), "pull",
        "pull", ("key", "pause"), "pull", "pull", ("key", "a1"),
        "pull", "pull", ("key", "b0"), "pull", "pull",
    ]


class ReenterSource:
    def __init__(self):
        self.first = True

    def __iter__(self):
        return self

    def __next__(self):
        if self.first:
            self.first = False
            return next(self.groups)
        return "a"


class ReenterTruth:
    def __init__(self):
        self.first = True

    def __bool__(self):
        if self.first:
            self.first = False
            next(self.groups)
        return True


class TruthKey:
    def __init__(self, verdict):
        self.verdict = verdict

    def __eq__(self, other):
        return self.verdict


def test_reentrant_advancement():
    # A source callback targeting the parent fails without wedging the parent.
    source = ReenterSource()
    groups = groupby(source)
    source.groups = groups
    raises(RuntimeError, next, groups)
    pair = next(groups)
    k = pair[0]
    child = pair[1]
    assert k == "a" and next(child) == "a"

    # A key callback targeting the active child cannot take its next item.
    def key(item):
        if item == "a1":
            return next(child)
        return item[0]

    groups = groupby(["a0", "a1", "a2"], key)
    child = next(groups)[1]
    assert next(child) == "a0"
    raises(RuntimeError, next, child)
    assert next(child) == "a2"

    # A truth callback targeting the parent leaves the candidate buffered
    # and the child valid after the guard raises.
    verdict = ReenterTruth()
    first = TruthKey(verdict)
    second = TruthKey(verdict)
    groups = groupby([first, second])
    verdict.groups = groups
    child = next(groups)[1]
    assert next(child) is first
    raises(RuntimeError, next, child)
    assert next(child) is second
    raises(StopIteration, next, groups)


test_construction_and_interleaving()
test_nested_grouping()
test_comparison_and_retry()
test_parent_failure_invalidates_child()
test_source_and_key_failures()
if sys.implementation.name == "clovervm":
    test_reentrant_advancement()
