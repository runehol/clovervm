import unittest


class Failure(Exception):
    pass


class Case(unittest.TestCase):
    failureException = Failure

    def fail(self, msg=None):
        self.last_message = msg
        unittest.TestCase.fail(self, msg)


def raised(expected, assertion, *args, **kwargs):
    try:
        assertion(*args, **kwargs)
    except expected as error:
        return error
    raise AssertionError("expected an exception")


case = Case("setUp")
count_equal = case.assertCountEqual
message = []

assert count_equal(first="aab", second=iter("aba"), msg=message) is None
assert count_equal([], ()) is None
assert count_equal({1: "left"}, {True: "right"}) is None
assert count_equal([1, 1, "x"], ("x", True, 1)) is None
assert raised(Failure, count_equal, [1, 1, 2], [1, 2, 2], message).args[0] is message
assert case.last_message is message
assert raised(Failure, count_equal, [], [1]).args == (None,)

first = [[1], {"x": 2}, [1], None, True]
second = [1, [1], None, {"x": 2}, [1]]
assert count_equal(first, second) is None
assert first == [[1], {"x": 2}, [1], None, True]
assert second == [1, [1], None, {"x": 2}, [1]]
raised(Failure, count_equal, [[1]], [[1], [1]])
raised(Failure, count_equal, [[1], [1]], [[1]])
raised(Failure, count_equal, [[]], [[], [2]])

shared = iter([1])
raised(Failure, count_equal, shared, shared)
raised(StopIteration, next, shared)
raised(TypeError, count_equal, 0)
raised(TypeError, count_equal, [], [], None, None)
raised(TypeError, count_equal, [], first=[])
raised(TypeError, count_equal, [], 0)


events = []


class Stream:
    def __init__(self, label, items, error=None):
        self.label = label
        self.items = iter(items)
        self.error = error

    def __iter__(self):
        return self

    def __next__(self):
        try:
            return next(self.items)
        except StopIteration:
            events.append(self.label)
            if self.error is not None:
                raise self.error
            raise


class Key:
    def __init__(self, value, hash_error=None, equal_error=None):
        self.value = value
        self.hash_error = hash_error
        self.equal_error = equal_error

    def __hash__(self):
        events.append("hash")
        if self.hash_error is not None:
            raise self.hash_error
        return 1

    def __eq__(self, other):
        if not isinstance(other, Key):
            return NotImplemented
        if self.equal_error is not None:
            error = self.equal_error
            self.equal_error = None
            raise error
        return self.value == other.value


assert count_equal(Stream("first", [Key(1)]), Stream("second", [Key(1)])) is None
assert events[:3] == ["first", "second", "hash"]

iteration_error = TypeError("iteration")
hash_error = ValueError("hash")
events.clear()
assert raised(TypeError, count_equal, Stream("first", [], iteration_error),
              Stream("second", [])) is iteration_error
assert events == ["first"]
events.clear()
assert raised(TypeError, count_equal, Stream("first", [Key(1, hash_error)]),
              Stream("second", [], iteration_error)) is iteration_error
assert events == ["first", "second"]

assert raised(ValueError, count_equal, [Key(1, hash_error)], []) is hash_error
assert count_equal([Key(1, TypeError("hash"))], [Key(1)]) is None

equal_error = TypeError("equality")
# An equality error while building a dict retries using the snapshots.
assert count_equal([Key(1, equal_error=equal_error), Key(1)],
                   [Key(1), Key(1)]) is None
# An equality error during dict comparison propagates.
assert raised(TypeError, count_equal, [Key(1)],
              [Key(1, equal_error=equal_error)]) is equal_error

late_error = ValueError("late equality")
assert raised(ValueError, count_equal, [[]],
              [[], [], Key(1, equal_error=late_error)]) is late_error
