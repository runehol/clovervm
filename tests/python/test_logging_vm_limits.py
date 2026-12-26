"""Explicit limits of the first managed logging slice."""

import logging
from io import StringIO


class BrokenWrite:
    def write(self, text):
        raise OSError("write failed")


class BrokenFlush:
    def write(self, text):
        return len(text)

    def flush(self):
        raise OSError("flush failed")


def test_stream_errors_propagate():
    logger = logging.getLogger("clover_logging_stream_error")
    logger.setLevel(logging.INFO)
    logger.propagate = False
    for case in ((BrokenWrite(), "write failed"),
                 (BrokenFlush(), "flush failed")):
        stream = case[0]
        message = case[1]
        handler = logging.StreamHandler(stream)
        logger.addHandler(handler)
        try:
            logger.info("line")
        except OSError as error:
            assert str(error) == message
        else:
            raise AssertionError("stream errors must propagate in this slice")
        finally:
            logger.removeHandler(handler)


def test_whole_result_limit():
    logger = logging.getLogger("clover_logging_limit")
    logger.setLevel(logging.INFO)
    logger.propagate = False
    stream = StringIO()
    handler = logging.StreamHandler(stream)
    logger.addHandler(handler)
    handler.setFormatter(logging.Formatter("x%(message)s"))
    try:
        logger.info("%1048576s", "x")
    except OverflowError as error:
        assert str(error) == "formatted string exceeds the 1,048,576-character limit"
    else:
        raise AssertionError("the formatter's literal must count toward the limit")
    assert stream.getvalue() == ""
    handler.setFormatter(logging.Formatter("%(message)s"))
    logger.info("%1048576s", "x")
    assert len(stream.getvalue()) == 1048577
    logger.removeHandler(handler)


def test_unsupported_configuration():
    for handler in logging.root.handlers[:]:
        logging.root.removeHandler(handler)
    try:
        logging.basicConfig(filename="not-created.log")
    except ValueError as error:
        assert "filename" in str(error)
    else:
        raise AssertionError("file logging is outside this slice")
    assert logging.root.handlers == []
    try:
        logging.Formatter("%(message)s", style="{")
    except TypeError:
        pass
    else:
        raise AssertionError("alternate formatter styles are outside this slice")


test_stream_errors_propagate()
test_whole_result_limit()
test_unsupported_configuration()
