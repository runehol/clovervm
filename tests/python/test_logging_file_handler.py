import io
import logging
import os
import tempfile


def read_bytes(path):
    with io.FileIO(path, "r") as reader:
        return reader.readall()


def test_append(path):
    with io.FileIO(path, "w") as initial:
        initial.write(b"previous\n")

    handler = logging.FileHandler(path, encoding="utf-8", errors="strict")
    logger.addHandler(handler)
    stream = handler.stream
    try:
        logger.warning("bl\u00e5")
        assert read_bytes(path) == b"previous\nbl\xc3\xa5\n"
        stream.write("pending\n")
        handler.close()
        handler.close()
        assert stream.closed and handler.stream is None
        assert read_bytes(path) == b"previous\nbl\xc3\xa5\npending\n"
        logger.warning("reopened")
        assert read_bytes(path).endswith(b"pending\nreopened\n")
    finally:
        logger.removeHandler(handler)
        handler.close()


class MisleadingMode(str):
    def __eq__(self, other):
        return other == "a"


def test_delayed_write(directory):
    path = os.path.join(directory, "delayed.log")
    cwd = os.getcwd()
    os.chdir(directory)
    try:
        absolute_path = os.path.join(os.getcwd(), "delayed.log")
        handler = logging.FileHandler("delayed.log", MisleadingMode("w"), delay=True)
    finally:
        os.chdir(cwd)
    logger.addHandler(handler)
    try:
        handler.flush()
        assert handler.baseFilename == absolute_path
        assert handler.stream is None and not os.path.exists(path)
        logger.warning("first")
        assert read_bytes(path) == b"first\n"
        handler.close()
        logger.warning("discarded")
        assert handler.stream is None and read_bytes(path) == b"first\n"
    finally:
        logger.removeHandler(handler)
        handler.close()


class FailingFlush(logging.FileHandler):
    def flush(self):
        raise OSError("flush failed")


opened_streams = []


class RejectStreamUpdate(logging.FileHandler):
    reject_open = True
    reject_close = False

    @property
    def stream(self):
        return self._stream

    @stream.setter
    def stream(self, stream):
        reject = self.reject_close if stream is None else self.reject_open
        if reject:
            raise AttributeError("stream update rejected")
        self._stream = stream

    def _open(self):
        stream = logging.FileHandler._open(self)
        opened_streams.append(stream)
        return stream


def test_stream_assignment_errors(path):
    try:
        RejectStreamUpdate(path)
    except AttributeError:
        assert len(opened_streams) == 1 and opened_streams[-1].closed
    else:
        assert False, "eager stream installation should propagate its error"

    handler = RejectStreamUpdate(path, delay=True)
    logger.addHandler(handler)
    try:
        try:
            logger.warning("rejected")
        except AttributeError:
            assert len(opened_streams) == 2 and opened_streams[-1].closed
        else:
            assert False, "lazy stream installation should propagate its error"

        handler.reject_open = False
        logger.warning("installed")
        handler.reject_close = True
        try:
            handler.close()
        except AttributeError:
            assert len(opened_streams) == 3 and opened_streams[-1].closed
        else:
            assert False, "a rejected stream clear should propagate its error"
    finally:
        logger.removeHandler(handler)
        for stream in opened_streams:
            stream.close()
        opened_streams.clear()


def test_errors(path, missing):
    try:
        logging.FileHandler(path, mode=None, delay=True)
    except TypeError:
        assert not os.path.exists(path)
    else:
        assert False, "delay should not defer a mode type error"

    try:
        logging.FileHandler(path, mode=MisleadingMode("w+"))
    except ValueError:
        assert not os.path.exists(path)
    else:
        assert False, "mode validation should use the underlying string"

    try:
        logging.FileHandler(missing)
    except FileNotFoundError:
        pass
    else:
        assert False, "eager open failure should propagate"

    handler = logging.FileHandler(missing, delay=True)
    logger.addHandler(handler)
    try:
        logger.warning("missing parent")
    except FileNotFoundError:
        assert handler.stream is None
    else:
        assert False, "delayed open failure should propagate"
    finally:
        logger.removeHandler(handler)
        handler.close()

    for options in ({"encoding": "ascii"}, {"errors": "backslashreplace"}):
        try:
            logging.FileHandler(path, **options)
        except LookupError:
            pass
        else:
            assert False, "unsupported text I/O options should fail"

    with io.FileIO(path, "w") as original:
        original.write(b"original")
    try:
        logging.FileHandler(path, "w", encoding=42)
    except TypeError:
        assert read_bytes(path) == b"original"
    else:
        assert False, "invalid encoding type should fail before truncation"

    try:
        logging.FileHandler(path, "w", encoding="\ud800")
    except UnicodeEncodeError:
        assert read_bytes(path) == b"original"
    else:
        assert False, "a malformed encoding should fail before truncation"

    try:
        logging.FileHandler(path, "x")
    except FileExistsError:
        pass
    else:
        assert False, "exclusive mode should reject an existing file"

    handler = FailingFlush(path, "w")
    stream = handler.stream
    try:
        handler.close()
    except OSError as error:
        assert str(error) == "flush failed"
    else:
        assert False, "close should propagate a flush failure"
    assert stream.closed and handler.stream is None
    handler.close()


def test_basic_config(path, unused):
    try:
        logging.basicConfig(filename=path, stream=None)
    except ValueError:
        assert not os.path.exists(path)
    else:
        assert False, "filename and stream should conflict"

    try:
        logging.basicConfig(filename=path, format="invalid")
    except ValueError:
        assert not os.path.exists(path)
    else:
        assert False, "invalid format should fail before opening the file"

    logging.basicConfig(filename=path, filemode="x", encoding="utf-8",
                        level="INFO", format="%(message)s")
    handler = logging.root.handlers[0]
    stream = handler.stream
    try:
        assert isinstance(handler, logging.FileHandler)
        logging.basicConfig(filename=unused)
        assert not os.path.exists(unused)
        logging.info("configured")
        try:
            logging.info("surrogate: " + chr(55296))
        except UnicodeEncodeError:
            pass
        else:
            assert False, "filename configuration should use strict UTF-8"
        assert read_bytes(path) == b"configured\n"

        borrowed = io.StringIO()
        logging.basicConfig(force=True, stream=borrowed)
        assert stream.closed and handler.stream is None
        logging.basicConfig(force=True, filename=path)
        assert not borrowed.closed
        borrowed.close()
        logging.info("appended")
        assert read_bytes(path) == b"configured\nINFO:root:appended\n"
    finally:
        for current in logging.root.handlers[:]:
            logging.root.removeHandler(current)
            current.close()
        logging.root.setLevel(logging.WARNING)


def test_replace_supplied_handlers(path):
    borrowed = io.StringIO()
    stream_handler = logging.StreamHandler(borrowed)
    file_handler = logging.FileHandler(path)
    owned = file_handler.stream
    replacement_output = io.StringIO()
    replacement = logging.StreamHandler(replacement_output)
    try:
        logging.basicConfig(handlers=(stream_handler, file_handler))
        logging.warning("original")
        owned.write("pending\n")
        logging.basicConfig(force=True, handlers=(replacement,))
        assert logging.root.handlers == [replacement]
        assert stream_handler._closed and not borrowed.closed
        assert owned.closed and file_handler.stream is None
        assert read_bytes(path) == b"WARNING:root:original\npending\n"
        logging.warning("replacement")
        assert borrowed.getvalue() == "WARNING:root:original\n"
        assert replacement_output.getvalue() == "WARNING:root:replacement\n"
    finally:
        logging.basicConfig(force=True, handlers=[], level=logging.WARNING)
        file_handler.close()
        borrowed.close()
        replacement_output.close()


logger = logging.getLogger("file_handler_test")
logger.propagate = False
logger.setLevel(logging.WARNING)
directory = tempfile.mkdtemp(prefix="clover-logging-")
try:
    test_append(os.path.join(directory, "append.log"))
    test_delayed_write(directory)
    test_errors(os.path.join(directory, "errors.log"),
                os.path.join(directory, "missing", "file.log"))
    test_stream_assignment_errors(os.path.join(directory, "stream_assignment.log"))
    test_basic_config(os.path.join(directory, "config.log"),
                      os.path.join(directory, "unused.log"))
    test_replace_supplied_handlers(os.path.join(directory, "supplied.log"))
finally:
    for name in os.listdir(directory):
        os.unlink(os.path.join(directory, name))
    os.rmdir(directory)
