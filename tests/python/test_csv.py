import csv


class Sink:
    def __init__(self):
        self.chunks = []
        self.result = object()

    def write(self, text):
        self.chunks.append(text)
        return self.result


sink = Sink()
writer = csv.writer(sink)
assert writer.writerow([]) is sink.result
assert writer.writerows([[""], ["x,y", 'a"b', "one\r\ntwo", None, 42]]) is None
assert sink.chunks == ["\r\n", '""\r\n', '"x,y","a""b","one\r\ntwo",,42\r\n']

reader = csv.reader("".join(sink.chunks).splitlines(True), dialect="excel")
assert iter(reader) is reader
assert reader.line_num == 0
assert next(reader) == [] and reader.line_num == 1
assert next(reader) == [""] and reader.line_num == 2
assert next(reader) == ["x,y", 'a"b', "one\r\ntwo", "", "42"]
assert reader.line_num == 4
assert next(reader, None) is None and next(reader, None) is None
try:
    reader.line_num = 0
    assert False
except AttributeError:
    pass

assert list(csv.reader(["", "a\r", "b\n", "c\r\n\r", ",", ",x,", 'a"b', ' "x"'])) == [
    [], ["a"], ["b"], ["c"], ["", ""], ["", "x", ""], ['a"b'], [' "x"'],
]
assert list(csv.reader(['"x', "", 'y"z,"a""b"'], "excel")) == [["xyz", 'a"b']]
assert list(csv.reader(['a,"'], None)) == [["a", ""]]
assert list(csv.reader(['"\x00\u00e9\n'])) == [["\x00\u00e9\n"]]

reader = csv.reader([b"not text", "a\nb", "ok"])
for line_num in (0, 1):
    try:
        next(reader)
        assert False
    except csv.Error:
        assert reader.line_num == line_num
assert next(reader) == ["ok"] and reader.line_num == 2


class Source:
    def __init__(self, items, error):
        self.items = items
        self.error = error
        self.acquisitions = 0
        self.index = 0

    def __iter__(self):
        self.acquisitions += 1
        return self

    def __next__(self):
        if self.index == len(self.items):
            raise StopIteration
        value = self.items[self.index]
        self.index += 1
        if value is self.error:
            raise self.error
        return value


error = ValueError("source error")
source = Source(['"partial\n', error, "fresh", "", "last"], error)
reader = csv.reader(source)
assert source.acquisitions == 1 and source.index == 0
try:
    next(reader)
    assert False
except ValueError as caught:
    assert caught is error
assert reader.line_num == 1 and source.index == 2
assert next(reader) == ["fresh"] and reader.line_num == 2
assert list(reader) == [[], ["last"]] and source.acquisitions == 1


class Text(str):
    def __len__(self):
        raise AssertionError

    def __iter__(self):
        raise AssertionError

    def __str__(self):
        raise AssertionError

    def __contains__(self, value):
        raise AssertionError

    def replace(self, old, new):
        raise AssertionError

    def rstrip(self, chars):
        raise AssertionError

    def split(self, sep):
        raise AssertionError


assert list(csv.reader([Text("a,b,\r\n")])) == [["a", "b", ""]]
sink = Sink()
writer = csv.writer(sink)


def replacement(self, text):
    raise AssertionError


original_write = Sink.write
Sink.write = replacement
assert writer.writerow([Text('a"b'), None, True, 1.5, b"x"]) is sink.result
Sink.write = original_write
assert sink.chunks == ['"a""b",,True,1.5,b\'x\'\r\n']
writer.writerow([None])
writer.writerow(["", None])
writer.writerow(["\r", "\n", "\v", "\x00"])
assert sink.chunks[1:] == ['""\r\n', ",\r\n", '"\r","\n",\v,\x00\r\n']


class Converted:
    def __init__(self, result):
        self.result = result
        self.calls = 0

    def __str__(self):
        self.calls += 1
        if isinstance(self.result, Exception):
            raise self.result
        return self.result


field = Converted(Text("x,y"))
row = Source(["first", field], error)
writer.writerow(row)
assert field.calls == 1 and row.acquisitions == 1
assert sink.chunks[-1] == 'first,"x,y"\r\n'
bad_row = Source(["partial", error], error)
try:
    writer.writerows([["before"], bad_row, ["after"]])
    assert False
except ValueError as caught:
    assert caught is error
assert sink.chunks[-1] == "before\r\n"

failure = StopIteration("conversion failed")
try:
    writer.writerows([[Converted(failure)], ["after"]])
    assert False
except StopIteration as caught:
    assert caught is failure
assert sink.chunks[-1] == "before\r\n"


class FailingSink:
    def write(self, text):
        raise error


remaining = Source([["before"], ["after"]], error)
try:
    csv.writer(FailingSink()).writerows(remaining)
    assert False
except ValueError as caught:
    assert caught is error
assert remaining.index == 1

try:
    writer.writerow(42)
    assert False
except csv.Error:
    pass


class NonCallableSink:
    write = None


for invalid_sink in (object(), NonCallableSink()):
    try:
        csv.writer(invalid_sink)
        assert False
    except TypeError:
        pass


def expect_error(expected, function, *args, **kwargs):
    try:
        function(*args, **kwargs)
    except expected as caught:
        return caught
    raise AssertionError("expected CSV call to fail")


class IntOption(int):
    pass


def check_format_options():
    assert (csv.QUOTE_MINIMAL, csv.QUOTE_ALL, csv.QUOTE_NONE) == (0, 1, 3)
    options = {"delimiter": ";", "quotechar": "!", "lineterminator": "END"}
    sink = Sink()
    writer = csv.writer(sink, "excel", **options)
    assert writer.writerow(["a;b", "a!b", "aD", "a\nb", "a\rb", "long", None]) is sink.result
    assert sink.chunks == ["!a;b!;!a!!b!;!aD!;!a\nb!;!a\rb!;long;END"]
    reader = csv.reader(["left;!up\n", "down!!there!;END\r\n", "END;x"], **options)
    assert next(reader) == ["left", "up\ndown!there", "END"] and reader.line_num == 2
    assert next(reader) == ["END", "x"] and reader.line_num == 3

    reader = csv.DictReader(["!a;a!;b", "x;!q!!r!"], **options)
    assert next(reader) == {"a;a": "x", "b": "q!r"}
    assert reader.line_num == 2
    assert list(csv.reader(['!a!!b!;c'], delimiter=";", quotechar="!", doublequote=False)) == [
        ['a!b!', 'c'],
    ]
    assert list(csv.reader(['"a,b"'], quotechar=None)) == [['"a', 'b"']]
    assert list(csv.reader(['"a,b"'], quoting=csv.QUOTE_NONE)) == [['"a', 'b"']]
    assert list(csv.reader(['a,b'], quoting=csv.QUOTE_ALL)) == [['a', 'b']]
    assert list(csv.reader(['a\x00b\x00'], delimiter="\x00")) == [['a', 'b', '']]

    sink = Sink()
    writer = csv.writer(sink, quoting=csv.QUOTE_ALL, delimiter=Text("\u2603"),
                        quotechar=Text("!"), lineterminator=Text(""))
    writer.writerows([[], [None], ["a", 2, "!"]])
    assert sink.chunks == ["", "!!", "!a!\u2603!2!\u2603!!!!"]


def check_option_validation():
    for factory in (csv.reader, csv.writer):
        target = [] if factory is csv.reader else Sink()
        for bad in ({"delimiter": ""}, {"delimiter": None}, {"quotechar": "!!"},
                    {"lineterminator": None}, {"quoting": True}, {"quoting": IntOption(1)},
                    {"quoting": None}, {"quoting": -1}, {"quotechar": None, "quoting": 0}):
            expect_error(TypeError, factory, target, **bad)
        for bad in ({"delimiter": "\n"}, {"quotechar": "\r"}, {"quotechar": ","},
                    {"lineterminator": "x,"}, {"lineterminator": 'x"', "quoting": 3}):
            expect_error(ValueError, factory, target, **bad)
        expect_error(OverflowError, factory, target, quoting=2 ** 31)
        expect_error(TypeError, factory, target, "excel", quotechar=None)
    expect_error(TypeError, csv.DictReader, [], quotechar=None)
    assert list(csv.DictReader(['"a,b"', 'x,y'], dialect=None, quotechar=None)) == [
        {'"a': 'x', 'b"': 'y'},
    ]

    quote_all = csv.QUOTE_ALL
    csv.QUOTE_ALL = 99
    try:
        sink = Sink()
        csv.writer(sink, quoting=quote_all).writerow(["a"])
        assert sink.chunks == ['"a"\r\n']
    finally:
        csv.QUOTE_ALL = quote_all


def check_option_callbacks():
    class DoubleQuote:
        def __init__(self, failure=None):
            self.calls = 0
            self.failure = failure

        def __bool__(self):
            self.calls += 1
            if self.failure is not None:
                raise self.failure
            return False

    class LookupSink(Sink):
        def __init__(self):
            Sink.__init__(self)
            self.lookups = 0

        @property
        def write(self):
            self.lookups += 1
            return self.write_record

        def write_record(self, text):
            self.chunks.append(text)
            return self.result

    sink = LookupSink()
    failure = ValueError("truth failed")
    option = DoubleQuote(failure)
    source = Source([], failure)
    expect_error(TypeError, csv.reader, source, delimiter="", doublequote=option)
    assert source.acquisitions == 1 and option.calls == 0
    expect_error(TypeError, csv.reader, source, "excel", dialect=None)
    assert source.acquisitions == 2
    assert expect_error(ValueError, csv.writer, sink, doublequote=option, quotechar="") is failure
    assert sink.lookups == 1 and option.calls == 1

    option = DoubleQuote()
    writer = csv.writer(sink, delimiter=";", quotechar="!", doublequote=option)
    row = Source([Converted("bad!"), failure], failure)
    expect_error(csv.Error, writer.writerow, row)
    assert row.index == 1 and sink.chunks == []
    assert writer.writerow(["a;b"]) is sink.result
    assert option.calls == 1 and sink.lookups == 2

    sink = Sink()
    writer = csv.writer(sink, quoting=csv.QUOTE_NONE, lineterminator="END")
    for value in (None, "\n", "\r", ",", '"', "aD"):
        expect_error(csv.Error, writer.writerow, [value])
    assert sink.chunks == []
    writer.writerows([[], ["", ""], ["ok"]])
    assert sink.chunks == ["END", ",END", "okEND"]


check_format_options()
check_option_validation()
check_option_callbacks()
