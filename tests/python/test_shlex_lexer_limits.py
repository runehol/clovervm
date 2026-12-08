# CloverVM deliberately accepts only explicit string input.
from shlex import shlex


class Stream:
    def read(self, size):
        raise AssertionError("stream input is outside this subset")


try:
    shlex()
    assert False
except TypeError:
    pass

for value in (None, 1, [], b"text", Stream()):
    try:
        shlex(value)
        assert False
    except TypeError:
        pass
