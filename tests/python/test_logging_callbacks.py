import logging
from io import StringIO


events = []


class MessageValue:
    def __str__(self):
        events.append("convert")
        logging.getLogger("logging_callbacks.inner").info("nested %s", "ok")
        return "outer"


class Fields(dict):
    def __getitem__(self, key):
        events.append(key)
        return dict.__getitem__(self, key)


stream = StringIO()
logging.basicConfig(force=True, stream=stream, level=logging.INFO,
                    format="%(name)s:%(message)s")
logger = logging.getLogger("logging_callbacks")
logger.info("value %s", MessageValue())
assert stream.getvalue() == (
    "logging_callbacks.inner:nested ok\n" +
    "logging_callbacks:value outer\n"
)
assert events == ["convert"]

fields = Fields()
fields["item"] = "mapped"
logger.info("field %(item)s", fields)
assert stream.getvalue().endswith("logging_callbacks:field mapped\n")
assert events == ["convert", "item"]


class HandlerSource:
    def __init__(self, handlers, events, error=None):
        self.handlers = iter(handlers)
        self.events = events
        self.error = error

    def __iter__(self):
        self.events.append(("iter", len(logging.root.handlers)))
        return self

    def __next__(self):
        self.events.append(("next", len(logging.root.handlers)))
        try:
            return next(self.handlers)
        except StopIteration:
            if self.error is not None:
                raise self.error
            raise


def test_supplied_handlers():
    first = logging.StreamHandler(StringIO())
    second = logging.StreamHandler(StringIO())
    third = logging.StreamHandler(StringIO())
    custom = logging.Formatter("custom: %(message)s")
    second.setFormatter(custom)
    calls = []
    source = HandlerSource((first, second, third, first), calls)
    logging.basicConfig(force=True, handlers=source, level=logging.INFO)
    assert calls == [("iter", 0), ("next", 0), ("next", 1), ("next", 2),
                     ("next", 3), ("next", 3)]
    assert logging.root.handlers == [first, second, third]
    assert first.formatter is not None and first.formatter is third.formatter
    assert second.formatter is custom
    logging.info("message")
    assert first.stream.getvalue() == third.stream.getvalue() == "INFO:root:message\n"
    assert second.stream.getvalue() == "custom: message\n"

    calls.clear()
    logging.basicConfig(handlers=source, stream=None, level=logging.ERROR)
    assert calls == [] and logging.root.level == logging.INFO
    assert logging.root.handlers == [first, second, third]

    for keyword in ("stream", "filename"):
        try:
            logging.basicConfig(force=True, handlers=source, **{keyword: None})
        except ValueError as error:
            assert str(error) == (
                "'stream' or 'filename' should not be specified together with 'handlers'"
            )
        else:
            raise AssertionError("conflicting keyword should fail")
        assert calls == [] and logging.root.handlers == []

    try:
        logging.basicConfig(handlers=source, format="invalid")
    except ValueError:
        assert calls == [] and logging.root.handlers == []
    else:
        raise AssertionError("format validation should precede iteration")

    logging.basicConfig(handlers=[], level=logging.DEBUG)
    assert logging.root.handlers == [] and logging.root.level == logging.DEBUG
    try:
        logging.basicConfig(handlers=0)
    except TypeError:
        assert logging.root.handlers == []
    else:
        raise AssertionError("a false non-iterable should fail")

    handler = logging.StreamHandler(StringIO())
    failure = RuntimeError("iterator failed")
    source = HandlerSource((handler,), calls, failure)
    try:
        logging.basicConfig(handlers=source, level=logging.ERROR, format="> %(message)s")
    except RuntimeError as error:
        assert error is failure
    else:
        raise AssertionError("iteration failure should propagate")
    assert calls == [("iter", 0), ("next", 0), ("next", 1)]
    assert logging.root.handlers == [handler] and logging.root.level == logging.DEBUG
    logging.info("partial")
    assert handler.stream.getvalue() == "> partial\n"

    replacement = logging.StreamHandler(StringIO())
    try:
        logging.basicConfig(force=True, handlers=(replacement,), filemode="w",
                            level=logging.ERROR)
    except ValueError as error:
        assert str(error) == "Unrecognised argument(s): filemode"
    else:
        raise AssertionError("filemode should fail after installing supplied handlers")
    assert logging.root.handlers == [replacement] and logging.root.level == logging.ERROR

    borrowed = StringIO()
    logging.basicConfig(force=True, handlers=None, stream=borrowed)
    assert logging.root.handlers[0].stream is borrowed


try:
    test_supplied_handlers()
finally:
    logging.basicConfig(force=True, handlers=[], level=logging.WARNING)


def test_record_filters():
    calls = []
    parent = logging.Logger("filter_test", logging.INFO)
    child = logging.Logger("filter_test.child")
    child.parent = parent
    first = logging.StreamHandler(StringIO())
    second = logging.StreamHandler(StringIO())
    below_threshold = logging.StreamHandler(StringIO())
    below_threshold.setLevel(logging.ERROR)
    inherited = logging.StreamHandler(StringIO())

    class EditRecord:
        def __init__(self, calls, records):
            self.calls = calls
            self.records = records

        @property
        def filter(self):
            self.calls.append("lookup")
            return self.edit

        def edit(self, record):
            self.calls.append("edit")
            self.records.append(record)
            record.msg = "edited %s"
            return 42

        def __call__(self, record):
            raise AssertionError("filter attribute takes precedence")

    class Veto:
        def __init__(self, calls, records):
            self.calls = calls
            self.records = records

        def __call__(self, record):
            self.calls.append("veto")
            assert record is self.records[0]
            return []

    def observe(record):
        calls.append("observe")
        assert record is records[0]
        return True

    def unexpected(record):
        raise AssertionError("filter should have been skipped")

    records = []
    edit = EditRecord(calls, records)
    veto = Veto(calls, records)
    assert child.addFilter(filter=edit) is None
    child.addFilter(edit)
    assert child.removeFilter(filter=unexpected) is None
    first.addFilter(veto)
    first.addFilter(unexpected)
    second.addFilter(observe)
    below_threshold.addFilter(unexpected)
    parent.addFilter(unexpected)
    inherited.addFilter(observe)
    child.addHandler(first)
    child.addHandler(second)
    child.addHandler(below_threshold)
    parent.addHandler(inherited)

    child.info("original %s", "message")
    assert calls == ["lookup", "lookup", "edit", "veto", "observe", "observe"]
    assert first.stream.getvalue() == below_threshold.stream.getvalue() == ""
    assert second.stream.getvalue() == inherited.stream.getvalue() == "edited message\n"

    record = records[0]
    assert logging.Filter().filter(record=object()) is True
    assert logging.Filter(name="filter_test").filter(record=record) is True
    assert logging.Filter("filter_test.child").filter(record) is True
    assert logging.Filter("filter_test.chil").filter(record) is False
    assert logging.Filter("another").filter(record) is False
    assert second.filter(record=record) is record
    assert second.handle(record=record) is record
    assert first.handle(record) is False

    child.removeFilter(edit)
    child.addFilter(veto)
    child.addFilter(unexpected)
    calls.clear()
    assert child.handle(record=record) is None
    assert calls == ["veto"]
    child.disabled = True
    child.handle(record)
    assert calls == ["veto"]


def test_filter_failure():
    logger = logging.Logger("filter_failure", logging.INFO)
    handler = logging.StreamHandler(StringIO())
    logger.addHandler(handler)
    failure = RuntimeError("filter failed")

    def fail(record):
        raise failure

    for target in (logger, handler):
        target.addFilter(fail)
        try:
            logger.info("message")
        except RuntimeError as error:
            assert error is failure
        else:
            raise AssertionError("filter failure should propagate")
        assert handler.stream.getvalue() == ""
        target.removeFilter(fail)


def test_log_record_constructor():
    class Message:
        def __init__(self, conversions):
            self.conversions = conversions

        def __str__(self):
            self.conversions.append("message")
            return "%(item)s"

    conversions = []
    message = Message(conversions)
    fields = {"item": "formatted"}
    exc_info = (ValueError, ValueError("example"), None)
    record = logging.LogRecord(name="source", level=25, pathname="/src/.log.py",
                               lineno=12, msg=message, args=(fields,),
                               exc_info=exc_info, func="caller", sinfo="stack",
                               unused=True)
    assert record.name == "source" and record.levelno == 25
    assert record.levelname == "Level 25"
    assert record.pathname == "/src/.log.py" and record.lineno == 12
    assert record.filename == ".log.py" and record.module == ".log"
    assert record.funcName == "caller" and record.stack_info == "stack"
    assert record.exc_info is exc_info and record.exc_text is None
    assert record.msg is message and record.args is fields and conversions == []
    assert not hasattr(record, "unused") and not hasattr(record, "message")
    fields["item"] = "edited"
    assert record.getMessage() == "edited" and conversions == ["message"]

    for args in (None, (), []):
        record = logging.LogRecord("source", logging.INFO, None, 0, "raw %s",
                                   args, None)
        assert record.args is args and record.getMessage() == "raw %s"
        assert record.levelname == "INFO"
        assert record.filename is None and record.module == "Unknown module"
        assert record.funcName is None and record.stack_info is None

    args = ({},)
    record = logging.LogRecord("source", "WARN", "/src/.log", 1, "%s", args, None)
    assert record.levelno == "WARN" and record.levelname == logging.WARNING
    assert record.module == ".log" and record.args is args
    assert record.getMessage() == "{}"

    class FailingPath(str):
        def rfind(self, sep):
            raise self.failure

    path = FailingPath("(unknown file)")
    for error_type in (TypeError, ValueError, AttributeError):
        path.failure = error_type("path derivation failed")
        record = logging.LogRecord("source", logging.INFO, path, 1, "text", (), None)
        assert record.pathname is path and record.filename is path
        assert record.module == "Unknown module"
    path.failure = RuntimeError("unexpected path failure")
    try:
        logging.LogRecord("source", logging.INFO, path, 1, "text", (), None)
    except RuntimeError as error:
        assert error is path.failure
    else:
        raise AssertionError("unexpected path errors should propagate")

    required = ("source", logging.INFO, "log.py", 1, "text", (), None)
    for args in (required[:-1], required + (None, None, None)):
        try:
            logging.LogRecord(*args)
        except TypeError:
            pass
        else:
            raise AssertionError("invalid record arity should fail")
    try:
        logging.LogRecord(*required, name="duplicate")
    except TypeError:
        pass
    else:
        raise AssertionError("duplicate record argument should fail")


def test_filter_record_replacement():
    class Replacement(logging.LogRecord):
        pass

    class FalsyReplacement(logging.LogRecord):
        def __bool__(self):
            return False

    class Capture(logging.Handler):
        def __init__(self, emitted, level=logging.NOTSET):
            logging.Handler.__init__(self, level)
            self.emitted = emitted

        def emit(self, record):
            self.emitted.append((self, record))

    class Override(Capture):
        def filter(self, record):
            return self.result

    def make_record(cls, level, message):
        return cls("replacement", level, "filter.py", 1, message, (), None)

    def expect_record(expected, result):
        def callback(record):
            assert record is expected
            return result
        return callback

    def unexpected(record):
        raise AssertionError("filter should have been skipped")

    emitted = []
    original = make_record(logging.LogRecord, logging.INFO, "original")
    first = make_record(logging.LogRecord, logging.DEBUG, "intermediate")
    last = make_record(Replacement, logging.WARNING, "logger replacement")
    local = make_record(Replacement, logging.DEBUG, "handler replacement")
    falsy = make_record(FalsyReplacement, logging.ERROR, "vetoed")

    parent = logging.Logger("replace", logging.CRITICAL)
    child = logging.Logger("replace.child", logging.INFO)
    child.parent = parent
    parent.addFilter(unexpected)
    child.addFilter(expect_record(original, first))
    child.addFilter(expect_record(first, last))
    child.addFilter(expect_record(last, 42))

    first_handler = Capture(emitted, logging.WARNING)
    first_handler.addFilter(expect_record(last, local))
    first_handler.addFilter(expect_record(local, True))
    sibling = Capture(emitted, logging.WARNING)
    ancestor = Capture(emitted, logging.WARNING)
    skipped = Capture(emitted, logging.ERROR)
    skipped.addFilter(unexpected)
    for handler in (first_handler, sibling, skipped):
        child.addHandler(handler)
    parent.addHandler(ancestor)

    assert child.handle(original) is None
    assert emitted == [(first_handler, local), (sibling, last), (ancestor, last)]
    assert original.msg == "original" and last.msg == "logger replacement"
    assert first_handler.handle(last) is local
    assert emitted[-1] == (first_handler, local)

    first_handler.addFilter(expect_record(local, falsy))
    first_handler.addFilter(unexpected)
    emitted.clear()
    assert child.handle(original) is None
    assert emitted == [(sibling, last), (ancestor, last)]

    child.addFilter(expect_record(last, []))
    child.addFilter(unexpected)
    emitted.clear()
    assert child.handle(original) is None and emitted == []

    override = Override(emitted)
    override.result = 42
    assert override.handle(original) == 42
    override.result = local
    assert override.handle(original) is local
    assert emitted == [(override, original), (override, local)]

    class OverrideLogger(logging.Logger):
        def filter(self, record):
            return self.result

    logger = OverrideLogger("override")
    output = Capture(emitted)
    logger.addHandler(output)
    logger.result = True
    logger.handle(original)
    logger.result = last
    logger.handle(original)
    # If neither logger nor ancestor has a handler, the replacement
    # supplies the record and the threshold for lastResort.
    logger.removeHandler(output)
    saved_last_resort = logging.lastResort
    try:
        logging.lastResort = ancestor
        logger.handle(original)
    finally:
        logging.lastResort = saved_last_resort
    assert emitted[-3:] == [(output, original), (output, last), (ancestor, last)]


test_record_filters()
test_filter_failure()
test_log_record_constructor()
test_filter_record_replacement()


def test_set_stream():
    class ObservedStream:
        def __init__(self):
            self.seen = []
            self.error = None
            self.closed = False

        def __eq__(self, other):
            raise AssertionError("setStream must compare identity")

        def flush(self):
            self.seen.append(self.handler.stream)
            if self.error is not None:
                raise self.error

        def close(self):
            self.closed = True

    previous = ObservedStream()
    replacement = StringIO()
    handler = logging.StreamHandler(previous)
    previous.handler = handler
    failure = RuntimeError("flush failed")
    previous.error = failure
    assert handler.setStream(stream=previous) is None
    assert previous.seen == []
    try:
        handler.setStream(replacement)
    except RuntimeError as error:
        assert error is failure
    else:
        raise AssertionError("setStream must propagate the flush exception")
    assert handler.stream is previous
    assert len(previous.seen) == 1 and previous.seen[0] is previous

    previous.error = None
    assert handler.setStream(replacement) is previous
    assert handler.stream is replacement
    assert len(previous.seen) == 2 and previous.seen[1] is previous
    assert not previous.closed

    logger = logging.Logger("logging_callbacks.swap")
    logger.propagate = False
    logger.addHandler(handler)
    logger.warning("new destination")
    assert replacement.getvalue() == "new destination\n"
    assert handler.setStream(None) is replacement
    assert handler.stream is None and not replacement.closed


def test_null_handler():
    def unexpected(record):
        raise AssertionError("null handler called a filter or emitted a record")

    class NullSubclass(logging.NullHandler):
        def emit(self, record):
            raise AssertionError("null handler dispatched to overridden emit")

    handler = logging.NullHandler(level="ERROR")
    assert isinstance(handler, logging.Handler) and handler.level == logging.ERROR
    assert "NullHandler" in logging.__all__
    assert handler.lock is None
    handler.lock = object()
    assert handler.createLock() is None and handler.lock is None
    handler.addFilter(unexpected)
    assert handler.handle(record=None) is None
    assert handler.emit(record=None) is None
    assert handler.flush() is None
    assert NullSubclass().handle(None) is None

    logger = logging.Logger("logging_callbacks.quiet")
    logger.propagate = False
    output = StringIO()
    fallback = logging.StreamHandler(output)
    saved_last_resort = logging.lastResort
    try:
        logging.lastResort = fallback
        logger.warning("fallback")
        logger.addHandler(handler)
        logger.warning("below handler level")
        logger.error("at handler level")
        assert output.getvalue() == "fallback\n"

        parent = logging.Logger("logging_callbacks.parent")
        parent.addHandler(fallback)
        logger.parent = parent
        logger.propagate = True
        logger.error("propagated")
        assert output.getvalue() == "fallback\npropagated\n"
    finally:
        logging.lastResort = saved_last_resort


test_set_stream()
test_null_handler()
