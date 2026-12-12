# CloverVM requires explicit input. CPython defaults to sys.stdin.
from shlex import shlex


try:
    shlex()
    assert False
except TypeError:
    pass


# The indexed lexer uses ordinary string operations. CPython's StringIO
# instead reads the underlying contents of a str subclass.
class CustomString(str):
    def __len__(self):
        return 4

    def __getitem__(self, index):
        return "x#\ny"[index]

    def find(self, substring, start=0):
        assert substring == "\n"
        assert start == 2
        return 2


assert list(shlex(CustomString("original"), posix=True)) == ["x", "y"]

try:
    shlex(None)
    assert False
except TypeError:
    pass
