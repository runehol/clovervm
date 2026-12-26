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


test_hierarchy_and_levels()
test_propagation_and_handlers()
