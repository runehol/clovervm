from collections import deque


def check_raises(kind, action, /, *args, **kwargs):
    try:
        action(*args, **kwargs)
    except kind as error:
        return error
    assert False


class SearchDeque(deque):
    def __len__(self):
        raise AssertionError

    def __iter__(self):
        raise AssertionError


def test_ring_and_call_forms():
    queue = SearchDeque(range(4), 4)
    queue.extend([8, 3, 8])
    assert queue.count(8) == 2
    assert queue.count(None) == 0
    assert queue.index(8) == 1
    assert queue.index(8, 2) == 3
    assert queue.index(8, -2, 100) == 3
    assert queue.index(8, True, -1) == 1
    assert queue.index(8, -(2**100), 2**100) == 1
    assert queue.index(8, 3, 4) == 3
    check_raises(ValueError, queue.index, 8, 0, 1)
    check_raises(ValueError, queue.index, 8, 2, 1)
    check_raises(ValueError, queue.index, 8, 2**100)
    check_raises(ValueError, queue.index, 8, 0, -(2**100))

    queue = deque([None])
    assert queue.count(None) == 1
    assert deque().count(None) == 0
    check_raises(ValueError, deque().index, None)
    check_raises(TypeError, queue.count)
    check_raises(TypeError, queue.count, 1, 2)
    check_raises(TypeError, queue.count, value=None)
    check_raises(TypeError, deque.count, object(), None)
    check_raises(TypeError, queue.index)
    check_raises(TypeError, queue.index, 1, 2, 3, 4)
    check_raises(TypeError, queue.index, value=None)
    check_raises(TypeError, queue.index, None, start=0)
    check_raises(TypeError, queue.index, None, 0, stop=1)


class StoredInt(int):
    def __index__(self):
        raise AssertionError

    def __int__(self):
        raise AssertionError


class Bound:
    def __init__(self, queue, events, label, result):
        self.queue = queue
        self.events = events
        self.label = label
        self.result = result

    def __index__(self):
        self.events.append(self.label)
        self.queue.append(self.label)
        return self.result


class FailingBound:
    def __init__(self, error):
        self.error = error

    def __index__(self):
        raise self.error


def test_bounds():
    queue = deque(["original"])
    events = []
    start = Bound(queue, events, "start", -2)
    start.__index__ = None
    stop = Bound(queue, events, "stop", 2**100)
    check_raises(TypeError, deque.index, object(), "start", start)
    assert events == []
    assert queue.index("start", start, stop) == 1
    assert events == ["start", "stop"]
    assert queue.index("start", StoredInt(1), StoredInt(2)) == 1

    bad = Bound(queue, events, "bad", "not an int")
    check_raises(TypeError, queue.index, "start", bad, stop)
    assert events == ["start", "stop", "bad"]
    check_raises(TypeError, queue.index, "start", None, stop)
    check_raises(TypeError, queue.index, "start", 0, None)
    check_raises(TypeError, queue.index, "start", 1.0)
    assert events == ["start", "stop", "bad"]

    failure = LookupError("bound failed")
    assert check_raises(
        LookupError, queue.index, "start", 0, FailingBound(failure)
    ) is failure


class Element:
    def __init__(self, events):
        self.events = events

    def __eq__(self, other):
        self.events.append("element")
        return NotImplemented


class Truth:
    def __init__(self, events):
        self.events = events

    def __bool__(self):
        self.events.append("truth")
        return True


class Needle:
    def __init__(self, events):
        self.events = events

    def __eq__(self, other):
        self.events.append("needle")
        return Truth(self.events)


def test_comparison_order():
    events = []
    item = Element(events)
    needle = Needle(events)
    queue = deque([item, item])
    assert queue.count(item) == 2
    assert queue.index(item) == 0
    assert events == []
    assert queue.count(needle) == 2
    assert events == ["element", "needle", "truth", "element", "needle", "truth"]
    events.clear()
    assert queue.index(needle) == 0
    assert events == ["element", "needle", "truth"]


class MutatingElement:
    def __init__(self, queue, stage, outcome):
        self.queue = queue
        self.stage = stage
        self.outcome = outcome
        self.events = []
        self.error = LookupError("comparison failed")

    def mutate(self):
        self.queue.clear()
        self.queue.append("replacement")
        if self.outcome == "error":
            raise self.error

    def __eq__(self, other):
        self.events.append("equality")
        if self.stage == "equality":
            self.mutate()
        return MutatingTruth(self)


class MutatingTruth:
    def __init__(self, element):
        self.element = element

    def __bool__(self):
        self.element.events.append("truth")
        if self.element.stage == "truth":
            self.element.mutate()
        return self.element.outcome == "hit"


def test_callback_mutation():
    queue = deque()
    for name in ("count", "index"):
        search = getattr(queue, name)
        for stage in ("equality", "truth"):
            for outcome in ("hit", "miss", "error"):
                queue.clear()
                element = MutatingElement(queue, stage, outcome)
                queue.append(element)
                if outcome == "error":
                    assert check_raises(LookupError, search, None) is element.error
                elif name == "index" and outcome == "hit":
                    assert search(None) == 0
                else:
                    failure = check_raises(RuntimeError, search, None)
                    assert str(failure) == "deque mutated during iteration"
                assert list(queue) == ["replacement"]
                expected = ["equality"]
                if stage == "truth" or outcome != "error":
                    expected.append("truth")
                assert element.events == expected


class Reverses:
    def __init__(self, queue):
        self.queue = queue

    def __eq__(self, other):
        self.queue.reverse()
        return False


def test_reverse_during_search():
    queue = deque()
    reversing = Reverses(queue)
    target = object()
    queue.extend([None, None, reversing, target])
    assert queue.count(target) == 0
    assert queue.popleft() is target
    queue.clear()
    queue.extend([None, None, reversing, target])
    check_raises(ValueError, queue.index, target)
    assert queue.popleft() is target


test_ring_and_call_forms()
test_bounds()
test_comparison_order()
test_callback_mutation()
test_reverse_during_search()
