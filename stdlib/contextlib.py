"""Utilities for with-statement contexts.

This is a small CloverVM-supported subset. Generator-based helpers such as
``contextmanager`` are omitted until generator semantics exist.
"""

import os
import sys


class AbstractContextManager:
    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc_value, traceback):
        return None


class closing(AbstractContextManager):
    def __init__(self, thing):
        self.thing = thing

    def __enter__(self):
        return self.thing

    def __exit__(self, exc_type, exc_value, traceback):
        self.thing.close()
        return None


class nullcontext(AbstractContextManager):
    def __init__(self, enter_result=None):
        self.enter_result = enter_result

    def __enter__(self):
        return self.enter_result

    def __exit__(self, exc_type, exc_value, traceback):
        return None


class suppress(AbstractContextManager):
    def __init__(self, *exceptions):
        self._exceptions = exceptions

    def __exit__(self, exc_type, exc_value, traceback):
        return exc_type is not None and issubclass(exc_type, self._exceptions)


class chdir(AbstractContextManager):
    def __init__(self, path):
        self.path = path
        self._old_cwd = []

    def __enter__(self):
        self._old_cwd.append(os.getcwd())
        try:
            os.chdir(self.path)
        except BaseException:
            self._old_cwd.pop()
            raise
        return None

    def __exit__(self, exc_type, exc_value, traceback):
        os.chdir(self._old_cwd.pop())
        return None


class _RedirectStream(AbstractContextManager):
    def __init__(self, new_target):
        self._new_target = new_target
        self._old_targets = []


class redirect_stdout(_RedirectStream):
    """Temporarily bind sys.stdout to a replacement stream."""

    def __enter__(self):
        self._old_targets.append(sys.stdout)
        sys.stdout = self._new_target
        return self._new_target

    def __exit__(self, exctype, excinst, exctb):
        sys.stdout = self._old_targets.pop()
        return None


class redirect_stderr(_RedirectStream):
    """Temporarily bind sys.stderr to a replacement stream."""

    def __enter__(self):
        self._old_targets.append(sys.stderr)
        sys.stderr = self._new_target
        return self._new_target

    def __exit__(self, exctype, excinst, exctb):
        sys.stderr = self._old_targets.pop()
        return None


__all__ = (
    "AbstractContextManager",
    "chdir",
    "closing",
    "nullcontext",
    "suppress",
    "redirect_stdout",
    "redirect_stderr",
)
