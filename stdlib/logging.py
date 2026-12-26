"""Basic hierarchical logging to text streams."""

import sys as _sys


CRITICAL = 50
FATAL = CRITICAL
ERROR = 40
WARNING = 30
WARN = WARNING
INFO = 20
DEBUG = 10
NOTSET = 0

BASIC_FORMAT = "%(levelname)s:%(name)s:%(message)s"

__all__ = ["CRITICAL", "DEBUG", "ERROR", "FATAL", "INFO", "NOTSET", "WARN", "WARNING", "Logger", "getLogger", "root"]

_name_to_level = {
    "CRITICAL": CRITICAL, "FATAL": FATAL, "ERROR": ERROR,
    "WARNING": WARNING, "WARN": WARN, "INFO": INFO,
    "DEBUG": DEBUG, "NOTSET": NOTSET,
}
_level_to_name = {
    CRITICAL: "CRITICAL", ERROR: "ERROR", WARNING: "WARNING",
    INFO: "INFO", DEBUG: "DEBUG", NOTSET: "NOTSET",
}


def _check_level(level):
    if isinstance(level, int):
        return level
    if isinstance(level, str) and level in _name_to_level:
        return _name_to_level[level]
    if isinstance(level, str):
        raise ValueError("Unknown level: " + repr(level))
    raise TypeError("Level not an integer or a valid string: " + repr(level))


class Logger:
    def __init__(self, name, level=NOTSET):
        self.name = name
        self.level = _check_level(level)
        self.parent = None
        self.propagate = True
        self.handlers = []
        self.disabled = False

    def setLevel(self, level):
        self.level = _check_level(level)

    def getEffectiveLevel(self):
        current = self
        while current is not None:
            if current.level:
                return current.level
            current = current.parent
        return NOTSET

    def isEnabledFor(self, level):
        return not self.disabled and level >= self.getEffectiveLevel()

    def addHandler(self, handler):
        if handler not in self.handlers:
            self.handlers.append(handler)

    def removeHandler(self, handler):
        if handler in self.handlers:
            self.handlers.remove(handler)


root = Logger("root", WARNING)
_loggers = {}
_missing_parents = {}


def _parent_for(name):
    end = name.rfind(".")
    while end > 0:
        parent = _loggers.get(name[:end])
        if parent is not None:
            return parent
        end = name.rfind(".", 0, end - 1)
    return root


def getLogger(name=None):
    if not name or isinstance(name, str) and name == root.name:
        return root
    if not isinstance(name, str):
        raise TypeError("A logger name must be a string")
    logger = _loggers.get(name)
    if logger is not None:
        return logger
    logger = Logger(name)
    _loggers[name] = logger
    logger.parent = _parent_for(name)
    end = name.rfind(".")
    while end > 0:
        prefix = name[:end]
        if prefix != root.name and prefix not in _loggers:
            waiting = _missing_parents.get(prefix)
            if waiting is None:
                _missing_parents[prefix] = [logger]
            else:
                waiting.append(logger)
        end = name.rfind(".", 0, end - 1)
    for child in _missing_parents.pop(name, ()):
        child.parent = _parent_for(child.name)
    return logger
