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
