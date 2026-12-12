# Python test set -- contextlib module
#
# Surface selected from Python 3.14's contextlib module help. This file does
# not copy CPython test code.

import contextlib
import os


class Resource:
    def __init__(self):
        self.closed = False

    def close(self):
        self.closed = True


manager = contextlib.AbstractContextManager()
assert manager.__enter__() is manager
assert manager.__exit__(None, None, None) is None

with contextlib.nullcontext(42) as value:
    assert value == 42

with contextlib.nullcontext() as value:
    assert value is None

resource = Resource()
with contextlib.closing(resource) as value:
    assert value is resource
    assert not resource.closed
assert resource.closed

with contextlib.suppress(ValueError):
    raise ValueError

after_suppressed = 7

try:
    with contextlib.suppress(TypeError):
        raise ValueError
    assert False
except ValueError:
    after_suppressed = 11

assert after_suppressed == 11

with contextlib.suppress(ValueError, TypeError):
    raise TypeError

original_cwd = os.getcwd()
fixture = original_cwd + "/clover-contextlib-chdir-" + str(os.getpid())
outer = fixture + "/step"
inner = outer + "/step"
created = []
try:
    for directory in (fixture, outer, inner):
        os.mkdir(directory)
        created.append(directory)
    os.chdir(fixture)
    manager = contextlib.chdir("step")

    with manager as value:
        assert value is None
        assert os.getcwd() == outer
        with manager:
            assert os.getcwd() == inner
        assert os.getcwd() == outer
    assert os.getcwd() == fixture

    body_error = ValueError("chdir body failed")
    try:
        with manager:
            with manager:
                raise body_error
    except ValueError as error:
        assert error is body_error
    else:
        assert False
    assert os.getcwd() == fixture

    with manager:
        with manager:
            try:
                with manager:
                    assert False
            except FileNotFoundError:
                assert os.getcwd() == inner
            else:
                assert False
        assert os.getcwd() == outer
    assert os.getcwd() == fixture

    for attempt in range(2):
        with manager:
            assert os.getcwd() == outer
        assert os.getcwd() == fixture
finally:
    os.chdir(original_cwd)
    while created:
        os.rmdir(created.pop())

assert contextlib.__all__[0] == "AbstractContextManager"
assert contextlib.__all__[1] == "chdir"
assert contextlib.__all__[4] == "suppress"
