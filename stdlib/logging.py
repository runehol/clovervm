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

__all__ = [
    "BASIC_FORMAT", "CRITICAL", "DEBUG", "ERROR", "FATAL", "INFO",
    "NOTSET", "WARN", "WARNING", "Formatter", "Handler", "Logger",
    "StreamHandler", "basicConfig", "critical", "debug", "error",
    "getLogger", "info", "log", "root", "warn", "warning",
]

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


def _has_percent_field(fmt):
    length = str.__len__(fmt)
    search = 0
    while True:
        start = str.find(fmt, "%(", search)
        if start < 0:
            return False
        position = start + 2
        while position < length:
            character = str.__getitem__(fmt, position)
            if character != "_" and not character.isalnum():
                break
            position += 1
        if position == start + 2 or position == length or character != ")":
            search = position
            continue
        position += 1
        while position < length and str.__getitem__(fmt, position) in "#0+ -":
            position += 1
        if position < length and str.__getitem__(fmt, position) == "*":
            position += 1
        else:
            while position < length and str.__getitem__(fmt, position).isdigit():
                position += 1
        if position < length and str.__getitem__(fmt, position) == ".":
            position += 1
            precision_start = position
            if position < length and str.__getitem__(fmt, position) == "*":
                position += 1
            else:
                while position < length and str.__getitem__(fmt, position).isdigit():
                    position += 1
            if position == precision_start:
                search = position
                continue
        if position < length and str.__getitem__(fmt, position).lower() in "diouxefgcrsa%":
            return True
        search = position


class _LogRecord:
    def __init__(self, name, level, msg, args):
        self.name = name
        self.levelno = level
        self.levelname = _level_to_name.get(level)
        if self.levelname is None:
            self.levelname = "Level " + str(level)
        self.msg = msg
        if len(args) == 1 and isinstance(args[0], dict) and args[0]:
            args = args[0]
        self.args = args

    def getMessage(self):
        message = str(self.msg)
        if self.args:
            message = message % self.args
        return message


class Formatter:
    def __init__(self, fmt=None):
        self._fmt = fmt or "%(message)s"
        if not _has_percent_field(self._fmt):
            raise ValueError("Invalid format '" + str(self._fmt) + "' for '%' style")

    def format(self, record):
        record.message = record.getMessage()
        fields = {
            "message": record.message, "name": record.name,
            "levelname": record.levelname, "levelno": record.levelno,
        }
        try:
            return self._fmt % fields
        except KeyError as error:
            if error.__class__.__str__ is KeyError.__str__:
                arguments = error.args
                if len(arguments) == 0:
                    key = ""
                elif len(arguments) == 1:
                    key = repr(arguments[0])
                else:
                    key = repr(arguments)
            else:
                key = str(error)
            raise ValueError("Formatting field not found in record: "
                             + key)


_default_formatter = Formatter()


class Handler:
    def __init__(self, level=NOTSET):
        self.level = _check_level(level)
        self.formatter = None
        self._closed = False

    def setLevel(self, level):
        self.level = _check_level(level)

    def setFormatter(self, formatter):
        self.formatter = formatter

    def format(self, record):
        formatter = self.formatter
        if formatter is None:
            formatter = _default_formatter
        return formatter.format(record)

    def handle(self, record):
        self.emit(record)
        return True

    def emit(self, record):
        raise NotImplementedError("emit must be implemented by Handler subclasses")

    def flush(self):
        pass

    def close(self):
        self._closed = True


class StreamHandler(Handler):
    terminator = "\n"

    def __init__(self, stream=None):
        Handler.__init__(self)
        self.stream = _sys.stderr if stream is None else stream

    def flush(self):
        stream = self.stream
        if stream and hasattr(stream, "flush"):
            stream.flush()

    def emit(self, record):
        message = self.format(record)
        self.stream.write(message + self.terminator)
        self.flush()


class _StderrHandler(StreamHandler):
    def __init__(self):
        Handler.__init__(self, WARNING)

    @property
    def stream(self):
        return _sys.stderr


lastResort = _StderrHandler()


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

    def callHandlers(self, record):
        current = self
        found = 0
        while current is not None:
            for handler in current.handlers:
                found += 1
                if record.levelno >= handler.level:
                    handler.handle(record)
            current = current.parent if current.propagate else None
        if not found and lastResort is not None and record.levelno >= lastResort.level:
            lastResort.handle(record)

    def _log(self, level, msg, args):
        self.callHandlers(_LogRecord(self.name, level, msg, args))

    def log(self, level, msg, *args):
        if not isinstance(level, int):
            raise TypeError("level must be an integer")
        if self.isEnabledFor(level):
            self._log(level, msg, args)

    def debug(self, msg, *args):
        if self.isEnabledFor(DEBUG):
            self._log(DEBUG, msg, args)

    def info(self, msg, *args):
        if self.isEnabledFor(INFO):
            self._log(INFO, msg, args)

    def warning(self, msg, *args):
        if self.isEnabledFor(WARNING):
            self._log(WARNING, msg, args)

    warn = warning

    def error(self, msg, *args):
        if self.isEnabledFor(ERROR):
            self._log(ERROR, msg, args)

    def critical(self, msg, *args):
        if self.isEnabledFor(CRITICAL):
            self._log(CRITICAL, msg, args)

    fatal = critical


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


def basicConfig(**kwargs):
    force = kwargs.pop("force", False)
    if force:
        for handler in root.handlers[:]:
            root.removeHandler(handler)
            handler.close()
    if root.handlers:
        return
    stream = kwargs.pop("stream", None)
    fmt = kwargs.pop("format", BASIC_FORMAT)
    level = kwargs.pop("level", None)
    if kwargs:
        raise ValueError("Unrecognised argument(s): " + ", ".join(kwargs))
    handler = StreamHandler(stream)
    handler.setFormatter(Formatter(fmt))
    root.addHandler(handler)
    if level is not None:
        root.setLevel(level)


def _ensure_basic_config():
    if not root.handlers:
        basicConfig()


def log(level, msg, *args):
    _ensure_basic_config()
    root.log(level, msg, *args)


def debug(msg, *args):
    _ensure_basic_config()
    root.debug(msg, *args)


def info(msg, *args):
    _ensure_basic_config()
    root.info(msg, *args)


def warning(msg, *args):
    _ensure_basic_config()
    root.warning(msg, *args)


warn = warning


def error(msg, *args):
    _ensure_basic_config()
    root.error(msg, *args)


def critical(msg, *args):
    _ensure_basic_config()
    root.critical(msg, *args)


fatal = critical
