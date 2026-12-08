"""Compare the managed CSV slice with CPython's csv (run with python3.14)."""

import csv
import importlib.util
from itertools import product
from pathlib import Path


root = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("clover_csv", root / "stdlib/csv.py")
managed = importlib.util.module_from_spec(spec)
spec.loader.exec_module(managed)


def read_events(module, lines, **options):
    reader = module.reader(lines, **options)
    events = []
    while True:
        try:
            row = next(reader)
        except StopIteration:
            events.append(("eof", reader.line_num))
            return events
        except module.Error:
            events.append(("error", reader.line_num))
        else:
            events.append((row, reader.line_num))


def dict_read_events(module, lines, names, **options):
    reader = module.DictReader(lines, names, restkey="a", restval="-", **options)
    events = []
    while True:
        try:
            row = next(reader)
        except StopIteration:
            events.append(("eof", reader.line_num))
            events.append((reader.fieldnames, reader.line_num))
            return events
        except module.Error:
            events.append(("error", reader.line_num))
        else:
            events.append((list(row.items()), reader.line_num))


class Sink:
    def __init__(self):
        self.chunks = []

    def write(self, text):
        self.chunks.append(text)
        return len(text)


def write_record(module, row, **options):
    sink = Sink()
    writer = module.writer(sink, **options)
    try:
        result = writer.writerow(row)
    except module.Error:
        result = "error"
    return sink.chunks, result


for length in range(5):
    for chars in product('a,"\r\n\x00', repeat=length):
        text = "".join(chars)
        for cut in range(len(text) + 1):
            lines = [text[:cut], text[cut:], "next"]
            assert read_events(managed, lines) == read_events(csv, lines), lines

records = ("", "a", "a,a", "x,y,z", '""', '"a\nb",c', "bad\nline", b"not text")
for lines in product(records, repeat=3):
    for names in (None, (), ("a",), ("a", "b", "a")):
        expected = dict_read_events(csv, lines, names)
        assert dict_read_events(managed, lines, names) == expected, (lines, names)

for length in range(4):
    for row in product(("", "a", " a ", ",", '"', "\r", "\n", "\0\u00e9", None, 42),
                       repeat=length):
        assert write_record(managed, row) == write_record(csv, row), row

limit = csv.field_size_limit()
lines = ["\u00e9" * limit, "\u00e9" * (limit + 1), "next"]
assert read_events(managed, lines) == read_events(csv, lines)

formats = (
    dict(delimiter=";", quotechar="!", lineterminator="END"),
    dict(delimiter=";", quotechar="!", doublequote=False, lineterminator=""),
    dict(delimiter=";", quotechar="!", quoting=csv.QUOTE_ALL),
    dict(delimiter=";", quotechar="!", quoting=csv.QUOTE_NONE, lineterminator="D"),
    dict(delimiter=";", quotechar=None),
    dict(delimiter="\x00", quotechar="\u2603", lineterminator="\u2602\n"),
    dict(delimiter="\U0001f9ca", quotechar="\x00"),
)
for options in formats:
    delimiter = options["delimiter"]
    quote = options["quotechar"] if options["quotechar"] is not None else '"'
    for length in range(4):
        for chars in product("a\r\nD" + delimiter + quote, repeat=length):
            line = "".join(chars)
            for cut in range(length + 1):
                lines = [line[:cut], line[cut:], "next"]
                assert read_events(managed, lines, **options) == read_events(csv, lines, **options), (
                    lines, options,
                )
        for row in product(("", "plain", delimiter, quote, "\r", "\n", "D\u2602", None, 42),
                           repeat=length):
            assert write_record(managed, row, **options) == write_record(csv, row, **options), (
                row, options,
            )
    # DictReader always passes a dialect explicitly. Spell out QUOTE_NONE for
    # a disabled quote character so Excel's quoting default is overridden.
    dict_options = options if options["quotechar"] is not None else dict(options, quoting=csv.QUOTE_NONE)
    for lines in (["x" + delimiter + "y", "", "a" + delimiter + "b"],
                  ["a" + delimiter + "b" + delimiter + "c", "x"]):
        for names in (None, ("a", "b")):
            assert dict_read_events(managed, lines, names, **dict_options) == dict_read_events(
                csv, lines, names, **dict_options,
            ), (lines, names, dict_options)

print("CSV differential passed for Excel and seven format configurations")
