from pathlib import PurePosixPath


def path_strings(paths):
    strings = []
    for path in paths:
        strings.append(str(path))
    return tuple(strings)


def check_paths():
    for case in (
        ((), ".", False, ()),
        (("",), ".", False, ()),
        (("././",), ".", False, ()),
        (("/",), "/", True, ()),
        (("//",), "//", True, ()),
        (("////",), "/", True, ()),
        (("a",), "a", False, (".",)),
        (("a/../b",), "a/../b", False, ("a/..", "a", ".")),
        (("a\\b",), "a\\b", False, (".",)),
        (("C:/a",), "C:/a", False, ("C:", ".")),
        (("old", "///a"), "/a", True, ("/",)),
        (("/old", "//a//./b/"), "//a/b", True, ("//a", "//")),
    ):
        path = PurePosixPath(*case[0])
        assert path.as_posix() == case[1]
        assert path.is_absolute() is case[2]
        ancestors = case[3]
        parents = path.parents
        assert len(parents) == len(ancestors)
        assert path_strings(parents) == ancestors
        assert path_strings(parents[:]) == ancestors
        assert path_strings(parents) == ancestors
        if ancestors:
            assert str(parents[0]) == str(path.parent)
        else:
            try:
                parents[0]
                assert False
            except IndexError:
                pass


def check_indexing():
    path = PurePosixPath("//a/b/c")
    assert path.as_posix() is str(path)
    parents = path.parents
    assert repr(parents) == "<PurePosixPath.parents>"
    assert str(parents[-3]) == str(parents[0]) == "//a/b"
    assert str(parents[-1]) == "//"
    assert str(parents[True]) == "//a"
    assert path_strings(parents[-20:20:2]) == ("//a/b", "//")
    assert path_strings(parents[::-1]) == ("//", "//a", "//a/b")
    assert parents[1:1] == ()
    assert isinstance(parents[:1], tuple)
    for index in (-4, 3, 1 << 80):
        try:
            parents[index]
            assert False
        except IndexError:
            pass
    for index in ("0", 1.0):
        try:
            parents[index]
            assert False
        except TypeError:
            pass
    try:
        parents[::0]
        assert False
    except ValueError:
        pass
    try:
        path.parents = ()
        assert False
    except AttributeError:
        pass


def check_rendering_override():
    class Rendered(str):
        def replace(self, old, new):
            assert old == new == "/"
            return "custom rendering"

    class Derived(PurePosixPath):
        def __str__(self):
            return self.rendered_type("text")

    Derived.rendered_type = Rendered
    assert Derived("a").as_posix() == "custom rendering"


def check_lazy_construction():
    class Derived(PurePosixPath):
        calls = []

        def __init__(self, *segments):
            self.calls.append(segments)
            PurePosixPath.__init__(self, *segments)

        def __str__(self):
            return "<" + PurePosixPath.__str__(self) + ">"

        @property
        def parent(self):
            raise AssertionError("ancestor construction must use the original path")

    calls = Derived.calls
    path = Derived("a/b/c")
    assert path.as_posix() == "<a/b/c>"
    assert path.is_absolute() is False
    parents = path.parents
    first = iter(parents)
    second = iter(parents)
    del path
    del parents
    assert calls == [("a/b/c",)]
    first_parent = next(first)
    assert isinstance(first_parent, Derived)
    assert str(first_parent) == "<a/b>"
    assert str(next(first)) == "<a>"
    assert str(next(second)) == "<a/b>"
    assert str(next(first)) == "<.>"
    assert calls == [("a/b/c",), ("a/b",), ("a",), ("a/b",), ("",)]
    assert next(first, None) is None
    assert next(first, None) is None
    assert path_strings(second) == ("<a>", "<.>")


def check_constructor_failure():
    class Derived(PurePosixPath):
        def __init__(self, segment):
            if segment == "a":
                raise StopIteration
            PurePosixPath.__init__(self, segment)

    parents = Derived("a/b").parents
    try:
        parents[0]
        assert False
    except StopIteration:
        pass
    iterator = iter(parents)
    try:
        next(iterator)
        assert False
    except RuntimeError:
        pass
    assert next(iterator, None) is None


def check_constructor_reentry():
    class Derived(PurePosixPath):
        active_iterator = None

        def __init__(self, segment):
            if self.active_iterator is not None:
                try:
                    next(self.active_iterator)
                    assert False
                except ValueError:
                    pass
            PurePosixPath.__init__(self, segment)

    iterator = iter(Derived("a/b").parents)
    Derived.active_iterator = iterator
    try:
        assert str(next(iterator)) == "a"
        assert str(next(iterator)) == "."
        assert next(iterator, None) is None
    finally:
        Derived.active_iterator = None


check_paths()
check_indexing()
check_rendering_override()
check_lazy_construction()
check_constructor_failure()
check_constructor_reentry()
