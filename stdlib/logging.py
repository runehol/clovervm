"""Basic hierarchical logging to text streams and files."""

import os as _os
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
_UNKNOWN_FILE = "(unknown file)"

__all__ = [
    "BASIC_FORMAT", "CRITICAL", "DEBUG", "ERROR", "FATAL", "FileHandler", "Filter", "INFO",
    "NOTSET", "WARN", "WARNING", "Formatter", "Handler", "LogRecord", "Logger", "NullHandler",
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


class LogRecord:
    """A logging event whose message is formatted on demand."""

    def __init__(self, name, level, pathname, lineno, msg, args, exc_info,
                 func=None, sinfo=None, **kwargs):
        self.name = name
        self.msg = msg
        if args and len(args) == 1 and isinstance(args[0], dict) and args[0]:
            args = args[0]
        self.args = args
        levelname = _level_to_name.get(level)
        if levelname is None:
            levelname = _name_to_level.get(level)
        if levelname is None:
            levelname = "Level " + str(level)
        self.levelname = levelname
        self.levelno = level
        self.pathname = pathname
        filename = pathname
        module = "Unknown module"
        if pathname is _UNKNOWN_FILE:
            filename = pathname[0:]
            module = filename
        elif isinstance(pathname, str):
            try:
                basename = _os.path.basename(pathname)
                module = _os.path.splitext(basename)[0]
                filename = basename
            except Exception as error:
                if not isinstance(error, (TypeError, ValueError, AttributeError)):
                    raise
        self.filename = filename
        self.module = module
        self.lineno = lineno
        self.funcName = func
        self.exc_info = exc_info
        self.exc_text = None
        self.stack_info = sinfo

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


class Filter:
    """Allow records from a named logger and its descendants."""

    def __init__(self, name=""):
        self.name = name
        self.nlen = len(name)

    def filter(self, record):
        if self.nlen == 0 or self.name == record.name:
            return True
        if record.name.find(self.name, 0, self.nlen) != 0:
            return False
        return record.name[self.nlen] == "."


class _Filterer:
    def __init__(self):
        self.filters = []

    def addFilter(self, filter):
        if filter not in self.filters:
            self.filters.append(filter)

    def removeFilter(self, filter):
        if filter in self.filters:
            self.filters.remove(filter)

    def filter(self, record):
        for callback in self.filters:
            if hasattr(callback, "filter"):
                result = callback.filter(record)
            else:
                result = callback(record)
            if not result:
                return False
            if isinstance(result, LogRecord):
                record = result
        return record


class Handler(_Filterer):
    def __init__(self, level=NOTSET):
        _Filterer.__init__(self)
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
        result = self.filter(record)
        if isinstance(result, LogRecord):
            record = result
        if result:
            self.emit(record)
        return result

    def emit(self, record):
        raise NotImplementedError("emit must be implemented by Handler subclasses")

    def flush(self):
        pass

    def close(self):
        self._closed = True


class NullHandler(Handler):
    """Discard records sent to this handler."""

    def __init__(self, level=NOTSET):
        Handler.__init__(self, level)
        self.createLock()

    def createLock(self):
        self.lock = None

    def handle(self, record):
        pass

    def emit(self, record):
        pass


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

    def setStream(self, stream):
        """Flush and replace the stream, returning the previous stream on change."""
        if stream is self.stream:
            return None
        previous = self.stream
        self.flush()
        self.stream = stream
        return previous


class FileHandler(StreamHandler):
    """Write log records to an owned UTF-8 file. Close the handler explicitly."""

    def __init__(self, filename, mode="a", encoding=None, delay=False, errors=None):
        import os

        if not isinstance(filename, str):
            raise TypeError("filename must be a string path")
        self.baseFilename = os.path.abspath(filename)
        if not isinstance(mode, str):
            raise TypeError("mode must be a string")
        self.mode = mode
        self.encoding = "utf-8" if encoding is None else encoding
        self.delay = delay
        self.errors = errors
        Handler.__init__(self)
        if delay:
            self.stream = None
        else:
            self._open_stream()

    def _open(self):
        import io

        mode = self.mode
        if not isinstance(mode, str):
            raise TypeError("mode must be a string")
        mode = str.__str__(mode)
        if mode not in ("a", "w", "x"):
            raise ValueError("FileHandler mode must be 'a', 'w', or 'x'")
        return io.open(self.baseFilename, mode, encoding=self.encoding, errors=self.errors)

    def _open_stream(self):
        stream = self._open()
        try:
            self.stream = stream
        except BaseException:
            stream.close()
            raise

    def emit(self, record):
        if self.stream is None:
            mode = self.mode
            if self._closed and isinstance(mode, str) and str.__eq__(mode, "w"):
                return
            self._open_stream()
        StreamHandler.emit(self, record)

    def close(self):
        stream = self.stream
        try:
            if stream is not None:
                try:
                    self.flush()
                finally:
                    try:
                        self.stream = None
                    finally:
                        stream.close()
        finally:
            Handler.close(self)


class _StderrHandler(StreamHandler):
    def __init__(self):
        Handler.__init__(self, WARNING)

    @property
    def stream(self):
        return _sys.stderr


lastResort = _StderrHandler()


class Logger(_Filterer):
    def __init__(self, name, level=NOTSET):
        _Filterer.__init__(self)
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

    def handle(self, record):
        if self.disabled:
            return
        result = self.filter(record)
        if not result:
            return
        if isinstance(result, LogRecord):
            record = result
        self.callHandlers(record)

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
        self.handle(LogRecord(self.name, level, _UNKNOWN_FILE, 0, msg,
                              args, None, "(unknown function)"))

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
    """Configure the root logger once, or replace its handlers with force=True.

    Pass handlers to install an iterable of existing handlers, or pass stream
    or filename to create one. Handlers without a formatter receive the
    formatter built from format (BASIC_FORMAT by default).
    """
    force = kwargs.pop("force", False)
    if force:
        for handler in root.handlers[:]:
            root.removeHandler(handler)
            handler.close()
    if root.handlers:
        return
    handlers = kwargs.pop("handlers", None)
    if handlers is None:
        if "filename" in kwargs and "stream" in kwargs:
            raise ValueError("'stream' and 'filename' should not be specified together")
        filename = kwargs.pop("filename", None)
        mode = kwargs.pop("filemode", "a")
        stream = kwargs.pop("stream", None)
    elif "filename" in kwargs or "stream" in kwargs:
        raise ValueError("'stream' or 'filename' should not be specified together with 'handlers'")
    encoding = kwargs.pop("encoding", None)
    errors = kwargs.pop("errors", None)
    fmt = kwargs.pop("format", BASIC_FORMAT)
    level = kwargs.pop("level", None)
    if handlers is None and kwargs:
        raise ValueError("Unrecognised argument(s): " + ", ".join(kwargs))
    formatter = Formatter(fmt)
    if handlers is None:
        if filename:
            handlers = [FileHandler(filename, mode, encoding, errors=errors)]
        else:
            handlers = [StreamHandler(stream)]
    for handler in handlers:
        if handler.formatter is None:
            handler.setFormatter(formatter)
        root.addHandler(handler)
    if level is not None:
        root.setLevel(level)
    if kwargs:
        raise ValueError("Unrecognised argument(s): " + ", ".join(kwargs))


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
