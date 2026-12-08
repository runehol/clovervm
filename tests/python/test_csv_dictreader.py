import csv


def raises(kind, fn, *args, **kwargs):
    try:
        fn(*args, **kwargs)
    except kind as error:
        return error
    assert False


class LoggedIterator:
    def __init__(self, label, items, events):
        self.label = label
        self.items = iter(items)
        self.events = events

    def __iter__(self):
        self.events.append((self.label, "iter"))
        return self

    def __next__(self):
        self.events.append((self.label, "next"))
        return next(self.items)


events = []
source = LoggedIterator("text", ['"first\n', 'name",age\r\n', "", "A,32"], events)
reader = csv.DictReader(f=source)
assert iter(reader) is reader
assert reader.line_num == 0
assert events == [("text", "iter")]
assert reader.fieldnames == ["first\nname", "age"]
assert reader.line_num == 2
assert next(reader) == {"first\nname": "A", "age": "32"}
assert reader.line_num == 4
assert events == [
    ("text", "iter"),
    ("text", "next"), ("text", "next"), ("text", "next"), ("text", "next"),
]

events = []
header = LoggedIterator("header", ["a", "b"], events)
source = LoggedIterator("text", ["first,second"], events)
reader = csv.DictReader(source, header)
assert events == [
    ("header", "iter"), ("header", "iter"),
    ("header", "next"), ("header", "next"), ("header", "next"),
    ("text", "iter"),
]
assert reader.fieldnames == ["a", "b"]
assert reader.line_num == 0
assert next(reader) == {"a": "first", "b": "second"}

names = ["a", 2, "a"]
fill = object()
reader = csv.DictReader(["x,y,z", "short", "1,2,3,4,5"], names, 2, fill, "excel")
assert reader.fieldnames is names
assert reader.dialect == "excel"
row = next(reader)
assert list(row) == ["a", 2]
assert row == {"a": "z", 2: "y"}
row = next(reader)
assert row["a"] is fill and row[2] is fill
assert next(reader) == {"a": "3", 2: ["4", "5"]}
reader.fieldnames = ("replacement",)
assert reader.fieldnames == ("replacement",)

reader = csv.DictReader(["", '""', "a,b"])
assert next(reader) == {None: [""]}
assert reader.fieldnames == []
assert next(reader) == {None: ["a", "b"]}
reader = csv.DictReader(["", "a,b", "c"], [])
assert next(reader) == {None: ["a", "b"]}
reader.fieldnames = None
assert reader.fieldnames == ["c"]
assert list(reader) == []
reader = csv.DictReader([])
assert next(reader, None) is None
assert reader.fieldnames is None and reader.line_num == 0

# Errors and EOF during the blank-skip loop leave the first read's count.
reader = csv.DictReader(["a,b", "", "", "bad\nline", "recovered", "", ""], dialect=None)
raises(csv.Error, next, reader)
assert reader.line_num == 2 and reader.reader.line_num == 4
assert next(reader) == {"a": "recovered", "b": None}
assert reader.line_num == 5
raises(StopIteration, next, reader)
assert reader.line_num == 6 and reader.reader.line_num == 7
assert reader.fieldnames == ["a", "b"] and reader.line_num == 7

reader = csv.DictReader([b"not text", "header", "data"])
raises(csv.Error, next, reader)
assert reader.line_num == 0
assert next(reader) == {"header": "data"}


class EndWithHeader:
    def __iter__(self):
        return self

    def __next__(self):
        self.reader.fieldnames = ["from callback"]
        raise StopIteration


source = EndWithHeader()
source.reader = csv.DictReader(source)
assert source.reader.fieldnames == ["from callback"]
assert source.reader.line_num == 0


class BadKey:
    def __hash__(self):
        raise key_error


key_error = ValueError("hash callback")
reader = csv.DictReader(["first", "second"], [BadKey()])
assert raises(ValueError, next, reader) is key_error
assert reader.line_num == 1
reader.fieldnames = ["recovered"]
assert next(reader) == {"recovered": "second"}


class ReplacingKey:
    def __hash__(self):
        reader.fieldnames = ["new", "missing"]
        return 314


key = ReplacingKey()
reader = csv.DictReader(["value"], [key], restval=fill)
row = next(reader)
assert list(row)[0] is key
assert list(row.values()) == ["value", fill]
assert reader.fieldnames == ["new", "missing"]

events = []
source = LoggedIterator("text", [], events)
header = LoggedIterator("header", ["name"], events)
raises(TypeError, csv.DictReader, source, 42)
raises(TypeError, csv.DictReader, source, header, f=[])
assert events == []
raises(TypeError, csv.DictReader)
