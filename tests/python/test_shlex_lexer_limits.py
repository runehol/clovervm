# CloverVM requires explicit input. CPython defaults to sys.stdin.
from shlex import shlex


try:
    shlex()
    assert False
except TypeError:
    pass

try:
    shlex(None)
    assert False
except TypeError:
    pass
