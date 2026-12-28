import logging
import sys
from io import StringIO


conversion_events = []


class Message:
    def __str__(self):
        conversion_events.append("convert")
        return "value"


class RecordCapture(logging.Handler):
    def __init__(self):
        logging.Handler.__init__(self)
        self.record = None

    def emit(self, record):
        self.record = record


class FalseLevel(int):
    def __bool__(self):
        return False


class FalsyStream:
    def __init__(self):
        self.events = []

    def __bool__(self):
        return False

    def write(self, text):
        self.events.append(("write", text))

    def flush(self):
        self.events.append(("flush", None))


class EmptyKeyFormat(str):
    def __mod__(self, values):
        raise KeyError()


class MultipleKeyFormat(str):
    def __mod__(self, values):
        raise KeyError("first", "second")


class CustomKeyError(KeyError):
    def __str__(self):
        return "custom-key"


class CustomKeyFormat(str):
    def __mod__(self, values):
        raise CustomKeyError("field")


def clear_root():
    for handler in logging.root.handlers[:]:
        logging.root.removeHandler(handler)
    logging.root.setLevel(logging.WARNING)


def test_hierarchy_and_levels():
    clear_root()
    assert logging.getLogger() is logging.root
    assert logging.getLogger(None) is logging.root
    assert logging.getLogger("") is logging.root
    assert logging.getLogger("root") is logging.root
    leaf = logging.getLogger("clover_logging_probe.branch.leaf")
    assert leaf is logging.getLogger("clover_logging_probe.branch.leaf")
    assert leaf.parent is logging.root
    assert leaf.level == logging.NOTSET
    assert leaf.getEffectiveLevel() == logging.WARNING
    parent = logging.getLogger("clover_logging_probe.branch")
    assert leaf.parent is parent
    top = logging.getLogger("clover_logging_probe")
    assert parent.parent is top
    top.setLevel("INFO")
    assert leaf.getEffectiveLevel() == logging.INFO
    assert leaf.isEnabledFor(logging.INFO)
    assert not leaf.isEnabledFor(logging.DEBUG)
    top.setLevel(logging.NOTSET)
    assert leaf.getEffectiveLevel() == logging.WARNING
    top.setLevel(FalseLevel(20))
    assert leaf.getEffectiveLevel() == logging.WARNING
    assert not leaf.isEnabledFor(logging.INFO)
    odd = logging.getLogger("clover_logging_probe..odd")
    assert odd.parent is logging.root
    empty_component = logging.getLogger("clover_logging_probe.")
    assert odd.parent is empty_component
    try:
        logging.getLogger(42)
    except TypeError:
        pass
    else:
        raise AssertionError("non-string logger names must fail")
    try:
        top.setLevel("UNKNOWN")
    except ValueError:
        pass
    else:
        raise AssertionError("unknown level names must fail")


def test_propagation_and_handlers():
    clear_root()
    root_output = StringIO()
    branch_output = StringIO()
    root_handler = logging.StreamHandler(root_output)
    branch_handler = logging.StreamHandler(branch_output)
    root_handler.setFormatter(logging.Formatter("%(name)s:%(levelno)d:%(message)s"))
    branch_handler.setFormatter(logging.Formatter("%(message)s"))
    root_handler.setLevel(logging.ERROR)
    logging.root.addHandler(root_handler)
    logging.root.addHandler(root_handler)
    assert len(logging.root.handlers) == 1
    branch = logging.getLogger("clover_logging_handlers")
    leaf = logging.getLogger("clover_logging_handlers.leaf")
    branch.addHandler(branch_handler)
    branch.setLevel(logging.DEBUG)
    logging.root.setLevel(logging.CRITICAL)
    leaf.info("quiet %d", 1)
    assert root_output.getvalue() == ""
    assert branch_output.getvalue() == "quiet 1\n"
    leaf.error("failed %s", "now")
    assert root_output.getvalue() == "clover_logging_handlers.leaf:40:failed now\n"
    assert branch_output.getvalue() == "quiet 1\nfailed now\n"
    branch.propagate = False
    leaf.critical("stopped")
    assert root_output.getvalue() == "clover_logging_handlers.leaf:40:failed now\n"
    assert branch_output.getvalue().endswith("stopped\n")
    branch.removeHandler(branch_handler)
    branch.propagate = True
    logging.root.removeHandler(root_handler)


def test_lazy_messages_and_formatters():
    clear_root()
    conversion_events.clear()

    stream = StringIO()
    logger = logging.getLogger("clover_logging_lazy")
    logger.setLevel(logging.INFO)
    logger.propagate = False
    first = logging.StreamHandler(stream)
    second = logging.StreamHandler(stream)
    second.setLevel(logging.ERROR)
    logger.addHandler(first)
    logger.addHandler(second)
    logger.debug("hidden %s", Message())
    assert conversion_events == []
    logger.info("shown %s", Message())
    assert conversion_events == ["convert"]
    assert stream.getvalue() == "shown value\n"
    logger.error("twice %s", Message())
    assert conversion_events == ["convert", "convert", "convert"]
    assert stream.getvalue().endswith("twice value\ntwice value\n")
    logger.removeHandler(first)
    logger.removeHandler(second)
    capture = RecordCapture()
    logger.addHandler(capture)
    logger.info("captured %s", Message())
    assert conversion_events == ["convert", "convert", "convert"]
    assert capture.record.__class__ is logging.LogRecord
    assert "LogRecord" in logging.__all__
    assert capture.record.name == logger.name
    assert capture.record.levelno == logging.INFO
    assert capture.record.pathname == capture.record.filename == "(unknown file)"
    assert capture.record.module == "(unknown file)" and capture.record.lineno == 0
    assert capture.record.funcName == "(unknown function)"
    assert capture.record.exc_info is None and capture.record.stack_info is None
    assert capture.record.msg == "captured %s"
    assert capture.record.getMessage() == "captured value"
    assert conversion_events == ["convert", "convert", "convert", "convert"]
    try:
        logging.Formatter("%(missing)s").format(capture.record)
    except ValueError as error:
        assert str(error) == "Formatting field not found in record: 'missing'"
    else:
        raise AssertionError("missing record fields must fail")
    for case in (
        (EmptyKeyFormat("%(message)s"), "Formatting field not found in record: "),
        (MultipleKeyFormat("%(message)s"),
         "Formatting field not found in record: ('first', 'second')"),
        (CustomKeyFormat("%(message)s"),
         "Formatting field not found in record: custom-key"),
    ):
        fmt = case[0]
        expected = case[1]
        try:
            logging.Formatter(fmt).format(capture.record)
        except ValueError as error:
            assert str(error) == expected
        else:
            raise AssertionError("format field lookup errors must be wrapped")
    for fmt in ("plain", "%s", "%(message).s", "%(message).d"):
        try:
            logging.Formatter(fmt)
        except ValueError as error:
            assert str(error) == "Invalid format '" + fmt + "' for '%' style"
        else:
            raise AssertionError("percent style needs a named field")
    malformed = "%("
    for unused in range(14):
        malformed += malformed
    try:
        logging.Formatter(malformed + ")s")
    except ValueError:
        pass
    else:
        raise AssertionError("malformed format must fail validation")
    raw_message = Message()
    before = len(conversion_events)
    logger.info(raw_message)
    assert len(conversion_events) == before
    assert capture.record.msg is raw_message
    assert capture.record.getMessage() == "value"
    assert len(conversion_events) == before + 1
    logger.removeHandler(capture)
    logger.propagate = True


def test_falsy_stream_flush():
    clear_root()
    logger = logging.getLogger("clover_logging_falsy_stream")
    logger.setLevel(logging.INFO)
    logger.propagate = False
    stream = FalsyStream()
    handler = logging.StreamHandler(stream)
    logger.addHandler(handler)
    logger.info("line")
    assert stream.events == [("write", "line\n")]
    logger.removeHandler(handler)
    logger.propagate = True


def test_basic_config_and_module_methods():
    clear_root()
    first = StringIO()
    second = StringIO()
    logging.basicConfig(stream=first, format="%(levelname)s|%(message)s", level="INFO")
    original_handler = logging.root.handlers[0]
    logging.basicConfig(stream=second, level=logging.DEBUG)
    assert logging.root.handlers[0] is original_handler
    assert logging.root.level == logging.INFO
    logging.debug("hidden")
    logging.info("mapped %(item)s", {"item": "ok"})
    logging.warning("warning %d", 2)
    logging.error("error %s", "text")
    logging.critical("critical")
    logging.log(logging.INFO, "general %r", "value")
    assert first.getvalue() == (
        "INFO|mapped ok\nWARNING|warning 2\nERROR|error text\n" +
        "CRITICAL|critical\nINFO|general 'value'\n"
    )
    assert second.getvalue() == ""
    logging.basicConfig(force=True, stream=second, level=logging.DEBUG)
    assert logging.root.handlers[0] is not original_handler
    logging.debug("new")
    assert second.getvalue() == "DEBUG:root:new\n"
    clear_root()


def test_stderr_binding_and_last_resort():
    clear_root()
    saved_stderr = sys.stderr
    first = StringIO()
    second = StringIO()
    try:
        sys.stderr = first
        handler = logging.StreamHandler()
        sys.stderr = second
        assert logging.lastResort.stream is second
        logger = logging.getLogger("clover_logging_unconfigured")
        logger.warning("fallback %s", "text")
        assert first.getvalue() == ""
        assert second.getvalue() == "fallback text\n"
        logger.addHandler(handler)
        logger.error("bound")
        assert first.getvalue() == "bound\n"
        logger.removeHandler(handler)
        clear_root()
        logging.warning("automatic %d", 3)
        assert second.getvalue() == "fallback text\nWARNING:root:automatic 3\n"
    finally:
        sys.stderr = saved_stderr
        clear_root()


test_hierarchy_and_levels()
test_propagation_and_handlers()
test_lazy_messages_and_formatters()
test_falsy_stream_flush()
test_basic_config_and_module_methods()
test_stderr_binding_and_last_resort()
