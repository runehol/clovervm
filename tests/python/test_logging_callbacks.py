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


test_record_filters()
test_filter_failure()
