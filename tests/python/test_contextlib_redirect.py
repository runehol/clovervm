import contextlib
from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
import sys


def check_capture(redirect, stream, other_stream, emit):
    original = getattr(sys, stream)
    other = getattr(sys, other_stream)
    capture = StringIO()
    inner = StringIO()
    rebound = StringIO()
    manager = redirect(new_target=capture)
    assert isinstance(manager, contextlib.AbstractContextManager)
    assert getattr(sys, stream) is original

    try:
        with manager as entered:
            assert entered is capture
            assert getattr(sys, other_stream) is other
            emit("outer")
            with redirect(inner) as entered_inner:
                assert entered_inner is inner
                emit("inner")
            assert getattr(sys, stream) is capture

            setattr(sys, stream, rebound)
            with manager as reentered:
                assert reentered is capture
                emit("reentered")
            assert getattr(sys, stream) is rebound
        assert getattr(sys, stream) is original

        failure = ValueError("body raised")
        try:
            with manager:
                emit("reused")
                try:
                    with manager:
                        emit("before rebinding")
                        setattr(sys, stream, rebound)
                        emit("after rebinding")
                        raise failure
                except ValueError as error:
                    assert error is failure
                    assert getattr(sys, stream) is capture
                    raise
            assert False, "redirection suppressed the body exception"
        except ValueError as error:
            assert error is failure
            assert getattr(sys, stream) is original
        assert getattr(sys, other_stream) is other
    finally:
        setattr(sys, stream, original)
        setattr(sys, other_stream, other)

    assert capture.getvalue() == "outer\nreentered\nreused\nbefore rebinding\n"
    assert inner.getvalue() == "inner\n"
    assert rebound.getvalue() == "after rebinding\n"


def check_binding_errors(redirect, stream):
    original = getattr(sys, stream)
    manager = redirect(None)

    def rejects(*args, **kwargs):
        try:
            redirect(*args, **kwargs)
        except TypeError:
            return
        assert False, "redirect accepted invalid arguments"

    rejects()
    rejects(None, None)
    rejects(target=None)
    rejects(None, new_target=None)

    try:
        delattr(sys, stream)
        try:
            with manager:
                assert False, "redirect entered with a missing stream"
        except AttributeError:
            assert not hasattr(sys, stream)
    finally:
        setattr(sys, stream, original)

    with manager as entered:
        assert entered is None
        assert getattr(sys, stream) is None
    assert getattr(sys, stream) is original


def print_stdout(text):
    print(text)


def print_stderr(text):
    print(text, file=sys.stderr)


assert "redirect_stdout" in contextlib.__all__
assert "redirect_stderr" in contextlib.__all__
check_capture(redirect_stdout, "stdout", "stderr", print_stdout)
check_capture(redirect_stderr, "stderr", "stdout", print_stderr)
check_binding_errors(redirect_stdout, "stdout")
check_binding_errors(redirect_stderr, "stderr")
