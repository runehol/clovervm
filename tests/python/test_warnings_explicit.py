import sys
import warnings
from io import StringIO


class CustomWarning(RuntimeWarning):
    pass


class Registry(dict):
    def get(self, *args):
        raise AssertionError("registry lookup override")

    def clear(self):
        raise AssertionError("registry clear override")

    def __setitem__(self, key, value):
        raise AssertionError("registry write override")


class Filename(str):
    def endswith(self, suffix):
        raise AssertionError("filename suffix override")

    def __eq__(self, other):
        raise AssertionError("module comparison override")


class ExplicitLine(int):
    def __lt__(self, other):
        raise AssertionError("explicit line comparison override")

    def __int__(self):
        raise AssertionError("line conversion override")


class FilterLine(int):
    def __eq__(self, other):
        raise AssertionError("filter line comparison override")


class Action(str):
    def __hash__(self):
        return str.__hash__(self)

    def __eq__(self, other):
        assert not reject_action_comparison
        return str.__eq__(self, other)


def emits(action, registry, *lines):
    warnings.resetwarnings()
    warnings.simplefilter(action, RuntimeWarning)
    for line in lines:
        warnings.warn_explicit("repeat", RuntimeWarning, "sample.py", line,
                               registry=registry)


def record(message, category, filename, lineno, file=None, line=None):
    events.append((message, category, filename, lineno, file, line))


def recorded_lines():
    lines = []
    for event in events:
        lines.append(event[3])
    return lines


events = []
original_showwarning = warnings.showwarning
warnings.showwarning = record
try:
    warnings.warn_explicit("quiet", DeprecationWarning, "sample.py", 1)
    warnings.warn_explicit("visible", DeprecationWarning, "__main__.py", 2)
    warnings.warn_explicit("shutdown", RuntimeWarning, "sample.py", 3, module=None)
    assert len(events) == 1
    assert events[0][1] is DeprecationWarning
    assert events[0][2:] == ("__main__.py", 2, None, None)
    events.clear()

    filename = Filename("__main__.py")
    warnings.warn_explicit("derived module", DeprecationWarning, filename,
                           ExplicitLine(3))
    warnings.warn_explicit("explicit module", DeprecationWarning, "sample.py", 4,
                           module=Filename("__main__"))
    assert events[0][2] is filename
    assert recorded_lines() == [3, 4]
    events.clear()
    try:
        warnings.warn_explicit("invalid module", RuntimeWarning, "sample.py", 4,
                               module=1)
    except TypeError:
        pass
    else:
        assert False

    warnings.resetwarnings()
    reject_action_comparison = False
    warnings.simplefilter(Action("ignore"), RuntimeWarning, lineno=FilterLine(4))
    reject_action_comparison = True
    warnings.warn_explicit("filtered", RuntimeWarning, "sample.py", 4)
    assert events == []
    warnings.resetwarnings()
    warnings.simplefilter("error", RuntimeWarning, lineno=9223372036854775808)
    try:
        warnings.warn_explicit("oversized filter", UserWarning, "sample.py", 1)
    except OverflowError:
        pass
    else:
        assert False

    registry = Registry()
    emits("default", registry, 5, 5, 6)
    assert recorded_lines() == [5, 6]
    assert registry[("repeat", RuntimeWarning, 5)]
    warnings.simplefilter("always", RuntimeWarning)
    warnings.warn_explicit("repeat", RuntimeWarning, "sample.py", 5,
                           registry=registry)
    assert recorded_lines() == [5, 6, 5]
    assert ("repeat", RuntimeWarning, 5) not in registry
    events.clear()

    emits("all", registry, 4, 4)
    assert recorded_lines() == [4, 4]
    events.clear()

    emits("module", registry, 1, 2, 1)
    assert recorded_lines() == [1]
    warnings.warn_explicit("repeat", RuntimeWarning, "other.py", 1, registry={})
    assert len(events) == 2
    events.clear()

    emits("once", registry, 1, 2, 1)
    assert recorded_lines() == [1]
    warnings.warn_explicit("repeat", RuntimeWarning, "other.py", 1, registry={})
    assert len(events) == 2
    events.clear()

    emits("once", None, 1, 2, 1)
    warnings.warn_explicit("repeat", RuntimeWarning, "other.py", 2)
    assert recorded_lines() == [1]
    events.clear()

    warnings.resetwarnings()
    active_filters = warnings.filters
    warnings.simplefilter("error", Warning)
    warnings.simplefilter("ignore", RuntimeWarning, lineno=7, append=True)
    warnings.simplefilter("ignore", RuntimeWarning, lineno=7, append=True)
    assert len(active_filters) == 2
    warning = CustomWarning("saved")
    try:
        warnings.warn_explicit(warning, UserWarning, "sample.py", 7)
    except CustomWarning as error:
        assert error is warning
    else:
        assert False
    warnings.simplefilter("ignore", RuntimeWarning, lineno=7)
    assert len(active_filters) == 2
    warnings.warn_explicit(warning, UserWarning, "sample.py", 7)
    try:
        warnings.warn_explicit(warning, UserWarning, "sample.py", 8)
    except CustomWarning as error:
        assert error is warning
    else:
        assert False
    assert events == []

    warnings.resetwarnings()
    assert warnings.filters is active_filters
    assert active_filters == []
    warnings.warn_explicit(warning, UserWarning, "sample.py", 8)
    assert events[0][0] is warning
    assert events[0][1] is CustomWarning

    for invalid in ("unknown", None):
        try:
            warnings.simplefilter(invalid)
        except ValueError:
            pass
        else:
            assert False
    try:
        warnings.warn_explicit("bad registry", UserWarning, "sample.py", 1,
                               registry=[])
    except TypeError:
        pass
    else:
        assert False
    try:
        warnings.warn_explicit("bad line", UserWarning, "sample.py", 2147483648)
    except OverflowError:
        pass
    else:
        assert False
finally:
    warnings.showwarning = original_showwarning


class ClosedStream:
    def write(self, text):
        raise OSError("closed")


original_stderr = sys.stderr
try:
    sys.stderr = StringIO()
    warnings.warn_explicit("normal output", RuntimeWarning, "sample.py", 12)
    assert sys.stderr.getvalue() == "sample.py:12: RuntimeWarning: normal output\n"
    target = StringIO()
    warnings.showwarning("explicit output", UserWarning, "sample.py", 13,
                         file=target, line="  example()  ")
    assert target.getvalue() == "sample.py:13: UserWarning: explicit output\n  example()\n"
    sys.stderr = ClosedStream()
    warnings.warn_explicit("closed stream", RuntimeWarning, "sample.py", 14)
    sys.stderr = None
    warnings.warn_explicit("no stream", RuntimeWarning, "sample.py", 15)
finally:
    sys.stderr = original_stderr
