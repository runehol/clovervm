# Checked against CPython 3.14.10. No CPython test code copied.
import builtins
import sys


assert SystemExit.__bases__ == (BaseException,)
assert not issubclass(SystemExit, Exception)

empty = SystemExit()
assert empty.args == () and empty.code is None
assert SystemExit(None).args == (None,)
payload = []
single = SystemExit(payload)
assert single.args[0] is payload and single.code is payload
multiple = SystemExit(7, "message")
assert multiple.args == (7, "message") and multiple.code is multiple.args
multiple.code = 9
assert multiple.args == (7, "message") and multiple.code == 9
multiple.__init__()
assert multiple.args == () and multiple.code == 9

try:
    raise SystemExit(12)
except SystemExit as error:
    assert error.code == 12
else:
    raise AssertionError("SystemExit was not caught")


def caught_exit(*args):
    cleanup = False
    try:
        try:
            sys.exit(*args)
        except Exception:
            raise AssertionError("SystemExit was caught by Exception")
        finally:
            cleanup = True
    except BaseException as error:
        assert cleanup and isinstance(error, SystemExit)
        return error
    raise AssertionError("sys.exit returned")


assert caught_exit().args == ()
assert caught_exit(None).args == ()
assert caught_exit(()).args == ()
assert caught_exit((7,)).code == 7
assert caught_exit(payload).code is payload


class StatusTuple(tuple):
    def __iter__(self):
        raise AssertionError("sys.exit iterated its tuple")

    def __getitem__(self, key):
        raise AssertionError("sys.exit used the subclass getter")

    def __len__(self):
        raise AssertionError("sys.exit used the subclass length")


status = StatusTuple((7, "message"))
error = caught_exit(status)
assert error.args == (7, "message")
assert error.code is status


class Exit(SystemExit):
    def __init__(self, *args):
        pass


saved = Exit(7)
assert saved.args == (7,) and saved.code is None
assert caught_exit(saved) is saved


def expect_type_error(function, /, *args, **kwargs):
    try:
        function(*args, **kwargs)
    except TypeError:
        return
    raise AssertionError("expected TypeError")


expect_type_error(sys.exit, status=7)
expect_type_error(sys.exit, 7, 8)
expect_type_error(SystemExit, code=7)
expect_type_error(SystemExit.__init__, BaseException(), 7)

saved_builtins = (builtins.isinstance, builtins.tuple, builtins.slice, builtins.len)
try:
    builtins.isinstance = None
    builtins.tuple = None
    builtins.slice = None
    builtins.len = lambda obj: 100
    try:
        sys.exit((42,))
    except SystemExit as error:
        assert error.args == (42,) and error.code == 42
    else:
        raise AssertionError("sys.exit returned")
finally:
    builtins.isinstance = saved_builtins[0]
    builtins.tuple = saved_builtins[1]
    builtins.slice = saved_builtins[2]
    builtins.len = saved_builtins[3]
