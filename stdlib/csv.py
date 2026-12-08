"""Read and write CSV with Excel defaults and optional format overrides."""

__all__ = ["Error", "reader", "writer", "DictReader",
           "QUOTE_MINIMAL", "QUOTE_ALL", "QUOTE_NONE"]

_QUOTE_MINIMAL = 0
_QUOTE_ALL = 1
_QUOTE_NONE = 3
QUOTE_MINIMAL = _QUOTE_MINIMAL
QUOTE_ALL = _QUOTE_ALL
QUOTE_NONE = _QUOTE_NONE

_QUOTING_UNSET = object()

_FIELD_LIMIT = 131072

_START_RECORD = 0
_START_FIELD = 1
_UNQUOTED = 2
_QUOTED = 3
_AFTER_QUOTE = 4
_AFTER_NEWLINE = 5


class Error(Exception):
    pass


def _check_dialect(dialect):
    if dialect is None:
        return
    if not isinstance(dialect, str):
        raise TypeError("dialect must be 'excel' or None")
    if str.__str__(dialect) != "excel":
        raise Error("unknown dialect")


def _format_char(value, name):
    if not isinstance(value, str):
        raise TypeError(name + " must be a one-character string")
    value = str.__str__(value)
    if len(value) != 1:
        raise TypeError(name + " must be a one-character string")
    return value


def _check_format_char(value, name, lineterminator):
    if value == "\r" or value == "\n":
        raise ValueError("bad " + name + " value")
    if value in lineterminator:
        raise ValueError("bad " + name + " or lineterminator value")


class _Format:
    def __init__(self, /, dialect=None, *, delimiter=",", doublequote=True,
                 lineterminator="\r\n", quotechar='"', quoting=_QUOTING_UNSET):
        _check_dialect(dialect)
        delimiter = _format_char(delimiter, "delimiter")
        doublequote = bool(doublequote)
        if not isinstance(lineterminator, str):
            raise TypeError("lineterminator must be a string")
        lineterminator = str.__str__(lineterminator)
        if quotechar is not None:
            quotechar = _format_char(quotechar, "quotechar")

        if quoting is _QUOTING_UNSET:
            # The named Excel dialect supplies its own quoting default.
            quoting = _QUOTE_NONE if quotechar is None and dialect is None else _QUOTE_MINIMAL
        else:
            if quoting.__class__ is not int:
                raise TypeError("quoting must be an integer")
            if quoting < -2147483648 or quoting > 2147483647:
                raise OverflowError("Python int too large to convert to C int")
            if quoting not in (_QUOTE_MINIMAL, _QUOTE_ALL, _QUOTE_NONE):
                raise TypeError("unsupported quoting value")
        if quotechar is None and quoting != _QUOTE_NONE:
            raise TypeError("quotechar must be set if quoting enabled")

        _check_format_char(delimiter, "delimiter", lineterminator)
        if quotechar is not None:
            _check_format_char(quotechar, "quotechar", lineterminator)
            if delimiter == quotechar:
                raise ValueError("bad delimiter or quotechar value")

        self.delimiter = delimiter
        self.doublequote = doublequote
        self.lineterminator = lineterminator
        self.quotechar = quotechar
        self.quoting = quoting


class _Reader:
    def __init__(self, source, options):
        self._source = source
        self._line_num = 0
        self._delimiter = options.delimiter
        self._quotechar = None if options.quoting == _QUOTE_NONE else options.quotechar
        self._after_quote_state = _AFTER_QUOTE if options.doublequote else _UNQUOTED

    @property
    def line_num(self):
        return self._line_num

    def __iter__(self):
        return self

    def __next__(self):
        row = []
        field = []
        state = _START_RECORD
        delimiter = self._delimiter
        quotechar = self._quotechar
        while True:
            try:
                line = next(self._source)
            except StopIteration:
                if state == _QUOTED:
                    row.append("".join(field))
                    return row
                raise

            if not isinstance(line, str):
                raise Error("iterator should return strings (open the file in text mode)")
            self._line_num += 1
            line = str.__str__(line)

            if state == _START_RECORD and (quotechar is None or quotechar not in line):
                body = line.rstrip("\r\n")
                # A short, unquoted record needs no per-character scan. A
                # longer record may still contain only fields within the limit.
                if len(body) <= _FIELD_LIMIT and "\r" not in body and "\n" not in body:
                    if not body:
                        return row
                    return body.split(delimiter)

            for char in line:
                if state == _QUOTED:
                    if char == quotechar:
                        state = self._after_quote_state
                        continue
                elif state == _AFTER_NEWLINE:
                    if char != "\r" and char != "\n":
                        raise Error("new-line character seen in unquoted field (use newline='')")
                    continue
                elif state == _AFTER_QUOTE and char == quotechar:
                    state = _QUOTED
                elif char == "\r" or char == "\n":
                    if state != _START_RECORD:
                        row.append("".join(field))
                    state = _AFTER_NEWLINE
                    continue
                elif char == delimiter:
                    row.append("".join(field))
                    field = []
                    state = _START_FIELD
                    continue
                elif char == quotechar and (state == _START_RECORD or state == _START_FIELD):
                    state = _QUOTED
                    continue
                else:
                    state = _UNQUOTED

                if len(field) == _FIELD_LIMIT:
                    raise Error("field larger than field limit (131072)")
                field.append(char)

            # A source boundary ends a record unless it falls inside quotes.
            # Only characters present in the source become part of the field.
            if state == _QUOTED:
                continue
            if state != _START_RECORD and state != _AFTER_NEWLINE:
                row.append("".join(field))
            return row


def reader(source, /, *dialect_args, **fmtparams):
    """Return an iterator over the CSV records in an iterable of text lines."""
    if len(dialect_args) > 1:
        raise TypeError("reader takes at most two positional arguments")
    lines = iter(source)
    return _Reader(lines, _Format(*dialect_args, **fmtparams))


class DictReader:
    """Map CSV rows to dictionaries using supplied or inferred field names."""

    def __init__(self, f, fieldnames=None, restkey=None, restval=None,
                 dialect="excel", *args, **fmtparams):
        if fieldnames is not None and iter(fieldnames) is fieldnames:
            fieldnames = list(fieldnames)
        self._fieldnames = fieldnames
        self.restkey = restkey
        self.restval = restval
        self.reader = reader(f, dialect, *args, **fmtparams)
        self.dialect = dialect
        self.line_num = 0

    @property
    def fieldnames(self):
        if self._fieldnames is None:
            try:
                names = next(self.reader)
            except StopIteration:
                pass
            else:
                self._fieldnames = names
        self.line_num = self.reader.line_num
        return self._fieldnames

    @fieldnames.setter
    def fieldnames(self, names):
        self._fieldnames = names

    def __iter__(self):
        return self

    def __next__(self):
        if self.line_num == 0:
            self.fieldnames  # Infer the header before reading a data row.

        fields = next(self.reader)
        # Publish the first read's count even if skipping blanks later fails.
        self.line_num = self.reader.line_num
        while fields == []:
            fields = next(self.reader)

        result = dict(zip(self.fieldnames, fields))
        # Key callbacks during dict construction can replace the header.
        header_length = len(self.fieldnames)
        row_length = len(fields)
        if row_length > header_length:
            result[self.restkey] = fields[header_length:]
        elif row_length < header_length:
            for name in self.fieldnames[row_length:]:
                result[name] = self.restval
        return result


def _contains_terminator_char(text, terminator_chars):
    for char in text:
        if char in terminator_chars:
            return True
    return False


class _Writer:
    def __init__(self, write, options):
        self._write = write
        self._delimiter = options.delimiter
        self._quotechar = options.quotechar
        self._quote_all = options.quoting == _QUOTE_ALL
        self._quote_none = options.quoting == _QUOTE_NONE
        self._doubled_quote = None
        if not self._quote_none and options.doublequote:
            self._doubled_quote = options.quotechar + options.quotechar
        self._lineterminator = options.lineterminator
        # CR/LF are always special. Index extra characters once so the field
        # scan is linear even for a long custom terminator.
        extra_chars = options.lineterminator.strip("\r\n")
        terminator_chars = None
        if extra_chars:
            terminator_chars = {}
            for char in extra_chars:
                terminator_chars[char] = None
        self._terminator_chars = terminator_chars

    def writerow(self, row, /):
        """Write one record and return the result of the stream's write call."""
        try:
            fields = iter(row)
        except TypeError:
            raise Error("iterable expected")

        delimiter = self._delimiter
        quotechar = self._quotechar
        quote_all = self._quote_all
        quote_none = self._quote_none
        doubled_quote = self._doubled_quote
        terminator_chars = self._terminator_chars
        encoded = []
        while True:
            try:
                field = next(fields)
            except StopIteration:
                break
            if field is None:
                text = ""
            elif isinstance(field, str):
                text = str.__str__(field)
            else:
                text = str.__str__(str(field))

            if quotechar is not None and quotechar in text:
                if doubled_quote is None:
                    raise Error("need to escape, but no escapechar set")
                text = quotechar + text.replace(quotechar, doubled_quote) + quotechar
            elif (quote_all or delimiter in text or "\r" in text or "\n" in text
                  or (terminator_chars is not None
                      and _contains_terminator_char(text, terminator_chars))):
                if quote_none:
                    raise Error("need to escape, but no escapechar set")
                text = quotechar + text + quotechar
            encoded.append(text)

        if len(encoded) == 1 and encoded[0] == "":
            if quote_none:
                raise Error("single empty field record must be quoted")
            encoded[0] = quotechar + quotechar
        return self._write(delimiter.join(encoded) + self._lineterminator)

    def writerows(self, rows, /):
        """Write each record from an iterable of rows."""
        for row in rows:
            _Writer.writerow(self, row)


def writer(stream, /, *dialect_args, **fmtparams):
    """Return a CSV writer for a stream with a callable write method."""
    if len(dialect_args) > 1:
        raise TypeError("writer takes at most two positional arguments")
    try:
        write = stream.write
    except AttributeError:
        raise TypeError('argument 1 must have a "write" method')
    if not callable(write):
        raise TypeError('argument 1 must have a "write" method')
    return _Writer(write, _Format(*dialect_args, **fmtparams))
