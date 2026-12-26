"""Read TOML 1.0 configuration. Date and time values are deferred."""

# Portions adapted from CPython v3.14.10 Lib/tomllib/_parser.py and _re.py.
# SPDX-License-Identifier: MIT
# SPDX-FileCopyrightText: 2021 Taneli Hukkinen
# Licensed to PSF under a Contributor Agreement.
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
# THE SOFTWARE.

__all__ = ["load", "loads", "TOMLDecodeError"]

_MAX_DEPTH = 128
_MAX_KEY_PARTS = 1000
_WS = " \t"
_ARRAY_WS = " \t\n"
_DIGITS = "0123456789"
_LOWER_HEX = "0123456789abcdef"
_HEX = _LOWER_HEX + "ABCDEF"
_BARE_KEY = _DIGITS + "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-_"
_ESCAPES = {
    "b": "\b", "t": "\t", "n": "\n", "f": "\f", "r": "\r", '"': '"', "\\": "\\",
}
_RADICES = {"b": ("01", 1), "o": ("01234567", 3), "x": (_HEX, 4)}


class TOMLDecodeError(ValueError):
    """Invalid TOML with an offset and one-based coordinates in the document."""

    def __init__(self, msg, doc, pos):
        self.msg = msg
        self.doc = doc
        self.pos = pos
        self.lineno = doc.count("\n", 0, pos) + 1
        self.colno = pos - doc.rfind("\n", 0, pos)
        if pos >= len(doc):
            location = "end of document"
        else:
            location = "line " + str(self.lineno) + ", column " + str(self.colno)
        ValueError.__init__(self, msg + " (at " + location + ")")


def load(fp, /, *, parse_float=float):
    """Read a binary stream to EOF and parse its UTF-8 contents."""
    data = fp.read()
    try:
        source = data.decode()
    except AttributeError:
        if not isinstance(data, bytearray):
            raise TypeError(
                "File must be opened in binary mode, e.g. use `open('foo.toml', 'rb')`"
            )
        source = bytes(data).decode()
    return loads(source, parse_float=parse_float)


def loads(s, /, *, parse_float=float):
    """Parse TOML from a string."""
    if not isinstance(s, str):
        raise TypeError("Expected str object, not '" + type(s).__name__ + "'")
    return _Parser(s.replace("\r\n", "\n"), parse_float).parse()


def _illegal_control(char, multiline):
    code = ord(char)
    return (code < 32 and char != "\t" and (char != "\n" or not multiline)) or code == 127


def _radix_integer(src, start, end, digit_bits):
    # Digits are already validated. Pack from the low end so the accumulator
    # stays below two bytes, regardless of the size of the resulting integer.
    data = bytearray()
    pending = 0
    pending_bits = 0
    for i in range(end - 1, start - 1, -1):
        char = src[i]
        if char == "_":
            continue
        digit = _LOWER_HEX.index(char.lower())
        pending = pending | (digit << pending_bits)
        pending_bits += digit_bits
        if pending_bits >= 8:
            data.append(pending & 255)
            pending = pending >> 8
            pending_bits -= 8
    if pending_bits:
        data.append(pending)
    return int.from_bytes(data, "little")


def _scan_digits(src, pos, digits):
    """Scan a digit run, with underscores only between digits."""
    end = len(src)
    while pos < end:
        if src[pos] in digits:
            pos += 1
        elif src[pos] == "_" and pos + 1 < end and src[pos + 1] in digits:
            pos += 2
        else:
            break
    return pos


def _digits_at(src, pos, width):
    if pos + width > len(src):
        return False
    for i in range(pos, pos + width):
        if src[i] not in _DIGITS:
            return False
    return True


def _clock_at(src, pos):
    return (
        _digits_at(src, pos, 2)
        and src[pos + 2:pos + 3] == ":"
        and _digits_at(src, pos + 3, 2)
        and src[pos + 5:pos + 6] == ":"
        and _digits_at(src, pos + 6, 2)
    )


def _starts_date_or_time(src, pos):
    # All four TOML 1.0 forms begin with one of these fixed-width fields.
    # Recognize the shape before numbers so a decimal prefix cannot win.
    return (
        _clock_at(src, pos)
        or (
            _digits_at(src, pos, 4)
            and src[pos + 4:pos + 5] == "-"
            and _digits_at(src, pos + 5, 2)
            and src[pos + 7:pos + 8] == "-"
            and _digits_at(src, pos + 8, 2)
        )
    )


class _Namespace:
    def __init__(self):
        self.children = {}
        self.explicit = False
        self.pending = False
        self.frozen = False

    def child(self, part):
        child = self.children.get(part)
        if child is None:
            child = _Namespace()
            self.children[part] = child
        return child


class _Tables:
    def __init__(self):
        self.data = {}
        self.namespace = _Namespace()
        self.pending = []

    def _node(self, key):
        node = self.namespace
        for part in key:
            node = node.child(part)
        return node

    def explicit(self, key):
        node = self.namespace
        for part in key:
            node = node.children.get(part)
            if node is None:
                return False
        return node.explicit

    def frozen(self, key):
        node = self.namespace
        for part in key:
            node = node.children.get(part)
            if node is None:
                return False
            if node.frozen:
                return True
        return False

    def mark_explicit(self, key):
        self._node(key).explicit = True

    def freeze(self, key):
        self._node(key).frozen = True

    def defer_dotted_prefixes(self, header, key):
        # Dotted siblings within this section can still share these prefixes.
        if len(key) == 1:
            return None
        node = self._node(header)
        for i in range(len(key) - 1):
            node = node.child(key[i])
            if node.explicit:
                return header + key[:i + 1]
            if not node.pending:
                node.pending = True
                self.pending.append(node)
        return None

    def end_section(self):
        for node in self.pending:
            node.pending = False
            node.explicit = True
        self.pending.clear()

    def next_array_item(self, key):
        parent = self._node(key[:-1])
        node = _Namespace()
        node.explicit = True
        parent.children[key[-1]] = node

    def nest(self, key, *, descend_arrays):
        table = self.data
        for part in key:
            if part not in table:
                table[part] = {}
            table = table[part]
            if descend_arrays and isinstance(table, list):
                table = table[-1]
            if not isinstance(table, dict):
                raise KeyError
        return table

    def append_table(self, key):
        parent = self.nest(key[:-1], descend_arrays=True)
        name = key[-1]
        if name not in parent:
            parent[name] = []
        array = parent[name]
        if not isinstance(array, list):
            raise KeyError
        array.append({})


class _Parser:
    def __init__(self, src, parse_float):
        self.src = src
        self.end = len(src)
        self.pos = 0
        self.parse_float = parse_float

    def _peek(self):
        return self.src[self.pos:self.pos + 1]

    def _space(self, chars=_WS):
        while self.pos < self.end and self.src[self.pos] in chars:
            self.pos += 1

    def _error(self, msg):
        raise TOMLDecodeError(msg, self.src, self.pos)

    def _eat(self, text):
        if self.src.startswith(text, self.pos):
            self.pos += len(text)
            return True
        return False

    def _comment(self):
        if self._eat("#"):
            self._skip_until("\n", multiline=False, require_delimiter=False)

    def _skip_until(self, delimiter, *, multiline, require_delimiter):
        end = self.src.find(delimiter, self.pos)
        if end == -1:
            end = self.end
            if require_delimiter:
                self.pos = end
                self._error("Expected " + repr(delimiter))
        while self.pos < end:
            char = self.src[self.pos]
            if _illegal_control(char, multiline):
                self._error("Found invalid character " + repr(char))
            self.pos += 1

    def _array_space(self):
        self._space(_ARRAY_WS)
        while self._peek() == "#":
            self._comment()
            self._space(_ARRAY_WS)

    def parse(self):
        tables = _Tables()
        header = ()
        while True:
            self._space()
            char = self._peek()
            if char == "":
                return tables.data
            if self._eat("\n"):
                continue
            if char in _BARE_KEY or char == '"' or char == "'":
                self._assignment(tables, header)
                self._space()
            elif char == "[":
                tables.end_section()
                header = self._header(tables)
                self._space()
            elif char != "#":
                self._error("Invalid statement")
            self._comment()
            if self.pos == self.end:
                return tables.data
            if not self._eat("\n"):
                self._error("Expected newline or end of document after a statement")

    def _header(self, tables):
        array = self._eat("[[")
        if not array:
            self.pos += 1
        self._space()
        key = self._key()
        if array:
            if tables.frozen(key):
                self._error("Cannot mutate immutable namespace " + repr(key))
            tables.next_array_item(key)
            try:
                tables.append_table(key)
            except KeyError:
                self._error("Cannot overwrite a value")
            if not self._eat("]]"):
                self._error("Expected ']]' at the end of an array declaration")
        else:
            if tables.explicit(key) or tables.frozen(key):
                self._error("Cannot declare " + repr(key) + " twice")
            tables.mark_explicit(key)
            try:
                tables.nest(key, descend_arrays=True)
            except KeyError:
                self._error("Cannot overwrite a value")
            if not self._eat("]"):
                self._error("Expected ']' at the end of a table declaration")
        return key

    def _assignment(self, tables, header):
        key = self._assignment_key()
        value = self._value(0)
        conflict = tables.defer_dotted_prefixes(header, key)
        if conflict is not None:
            self._error("Cannot redefine namespace " + repr(conflict))

        parent = header + key[:-1]
        if tables.frozen(parent):
            self._error("Cannot mutate immutable namespace " + repr(parent))
        self._insert(tables, parent, key[-1], value, inline=False)
        if isinstance(value, (dict, list)):
            tables.freeze(header + key)

    def _insert(self, tables, parent, name, value, *, inline):
        try:
            table = tables.nest(parent, descend_arrays=not inline)
        except KeyError:
            self._error("Cannot overwrite a value")
        if name in table:
            if inline:
                self._error("Duplicate inline table key " + repr(name))
            self._error("Cannot overwrite a value")
        table[name] = value

    def _assignment_key(self):
        key = self._key()
        if not self._eat("="):
            self._error("Expected '=' after a key in a key/value pair")
        self._space()
        return key

    def _key(self):
        parts = [self._key_part()]
        self._space()
        while self._eat("."):
            self._space()
            parts.append(self._key_part())
            if len(parts) > _MAX_KEY_PARTS:
                raise RecursionError("TOML key has more than the allowed " + str(_MAX_KEY_PARTS) + " parts")
            self._space()
        return tuple(parts)

    def _key_part(self):
        char = self._peek()
        if char == '"' or char == "'":
            return self._string(char, multiline=False)
        if char and char in _BARE_KEY:
            start = self.pos
            self._space(_BARE_KEY)
            return self.src[start:self.pos]
        self._error("Invalid initial character for a key part")

    def _string(self, quote, *, multiline):
        delimiter = quote + quote + quote if multiline else quote
        self.pos += len(delimiter)
        if multiline:
            self._eat("\n")
        start = self.pos
        if quote == "'":
            self._skip_until(delimiter, multiline=multiline, require_delimiter=True)
            value = self.src[start:self.pos]
            self.pos += len(delimiter)
        else:
            value = self._basic_string(delimiter, multiline)
        if multiline:
            if self._eat(quote):
                value += quote
                if self._eat(quote):
                    value += quote
        return value

    def _basic_string(self, delimiter, multiline):
        chunks = []
        start = self.pos
        while self.pos < self.end:
            char = self.src[self.pos]
            if char == '"' and self._eat(delimiter):
                chunks.append(self.src[start:self.pos - len(delimiter)])
                return "".join(chunks)
            if char == "\\":
                chunks.append(self.src[start:self.pos])
                chunks.append(self._escape(multiline))
                start = self.pos
            else:
                if _illegal_control(char, multiline):
                    self._error("Illegal character " + repr(char))
                self.pos += 1
        self._error("Unterminated string")

    def _escape(self, multiline):
        char = self.src[self.pos + 1:self.pos + 2]
        self.pos += 2
        if char in _ESCAPES:
            return _ESCAPES[char]
        if char == "u" or char == "U":
            width = 4 if char == "u" else 8
            digits = self.src[self.pos:self.pos + width]
            if len(digits) != width:
                self._error("Invalid hex value")
            code = 0
            for digit in digits:
                if digit not in _HEX:
                    self._error("Invalid hex value")
                code = code * 16 + _LOWER_HEX.index(digit.lower())
            self.pos += width
            if 55296 <= code <= 57343 or code > 1114111:
                self._error("Escaped character is not a Unicode scalar value")
            return chr(code)
        if multiline and char and char in _ARRAY_WS:
            if char != "\n":
                self._space()
                if self.pos == self.end:
                    return ""
                if not self._eat("\n"):
                    self._error("Unescaped '\\' in a string")
            self._space(_ARRAY_WS)
            return ""
        self._error("Unescaped '\\' in a string")

    def _array(self, depth):
        self.pos += 1
        values = []
        self._array_space()
        while not self._eat("]"):
            values.append(self._value(depth))
            self._array_space()
            if self._eat("]"):
                break
            if not self._eat(","):
                self._error("Unclosed array")
            self._array_space()
        return values

    def _inline_table(self, depth):
        self.pos += 1
        tables = _Tables()
        self._space()
        if self._eat("}"):
            return tables.data
        while True:
            key = self._assignment_key()
            value = self._value(depth)
            if tables.frozen(key):
                self._error("Cannot mutate immutable namespace " + repr(key))
            self._insert(tables, key[:-1], key[-1], value, inline=True)
            self._space()
            if self._eat("}"):
                return tables.data
            if not self._eat(","):
                self._error("Unclosed inline table")
            if isinstance(value, (dict, list)):
                tables.freeze(key)
            self._space()

    def _value(self, depth):
        char = self._peek()
        if char == '"' or char == "'":
            return self._string(char, multiline=self.src.startswith(char + char + char, self.pos))
        if self._eat("true"):
            return True
        if self._eat("false"):
            return False
        if char == "[" or char == "{":
            if depth == _MAX_DEPTH:
                raise RecursionError("TOML value nesting limit exceeded")
            if char == "[":
                return self._array(depth + 1)
            return self._inline_table(depth + 1)
        if _starts_date_or_time(self.src, self.pos):
            self._error("Date and time literals are not supported")
        return self._number()

    def _float(self, start):
        value = self.parse_float(self.src[start:self.pos])
        if isinstance(value, (dict, list)):
            raise ValueError("parse_float must not return dicts or lists")
        return value

    def _number(self):
        src = self.src
        start = self.pos
        pos = start
        if self._peek() == "+" or self._peek() == "-":
            pos += 1

        special = src[pos:pos + 3]
        if special == "nan" or special == "inf":
            self.pos = pos + 3
            return self._float(start)
        if not _digits_at(src, pos, 1):
            self._error("Invalid value")

        if src[pos] == "0":
            if pos == start:
                radix = _RADICES.get(src[pos + 1:pos + 2])
                if radix is not None:
                    digits = radix[0]
                    first = pos + 2
                    if first < self.end and src[first] in digits:
                        self.pos = _scan_digits(src, first + 1, digits)
                        return _radix_integer(src, first, self.pos, radix[1])
            pos += 1
        else:
            pos = _scan_digits(src, pos + 1, _DIGITS)

        is_float = False
        if src[pos:pos + 1] == "." and _digits_at(src, pos + 1, 1):
            pos = _scan_digits(src, pos + 2, _DIGITS)
            is_float = True
        if src[pos:pos + 1] == "e" or src[pos:pos + 1] == "E":
            exponent = pos + 1
            sign = src[exponent:exponent + 1]
            if sign == "+" or sign == "-":
                exponent += 1
            if _digits_at(src, exponent, 1):
                pos = _scan_digits(src, exponent + 1, _DIGITS)
                is_float = True
        self.pos = pos
        if is_float:
            return self._float(start)
        return int(src[start:pos])
