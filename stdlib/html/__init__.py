"""Escape HTML text and decode HTML5 character references."""

# Escape and character-reference rules adapted from CPython v3.14.10,
# Lib/html/__init__.py. See PSF-LICENSE.
from html._entities import _HTML5, _MAX_NAME_LENGTH

__all__ = ['escape', 'unescape']

# CPython's defaults for numeric references. CloverVM has no configurable
# decimal conversion limit. The C1 table includes the five unchanged controls.
_MAX_DECIMAL_DIGITS = 4300
_MAX_CODEPOINT = 1114111
_HEX_DIGITS = '0123456789abcdefABCDEF'
_C1 = (
    '\u20ac\x81\u201a\u0192\u201e\u2026\u2020\u2021'
    + '\u02c6\u2030\u0160\u2039\u0152\x8d\u017d\x8f'
    + '\x90\u2018\u2019\u201c\u201d\u2022\u2013\u2014'
    + '\u02dc\u2122\u0161\u203a\u0153\x9d\u017e\u0178'
)


def escape(s, quote=True):
    """Replace HTML special characters and, by default, both quotes."""
    s = s.replace('&', '&amp;')
    s = s.replace('<', '&lt;')
    s = s.replace('>', '&gt;')
    if quote:
        s = s.replace('"', '&quot;')
        s = s.replace("'", '&#x27;')
    return s


def _numeric_character(code):
    if code == 0 or 55296 <= code <= 57343 or code > _MAX_CODEPOINT:
        return '\ufffd'
    if 128 <= code <= 159:
        return _C1[code - 128]
    # Discard the same controls and noncharacters as CPython.
    if (1 <= code <= 8 or code == 11 or 14 <= code <= 31 or code == 127
            or 64976 <= code <= 65007 or (code & 65535) >= 65534):
        return ''
    return chr(code)


def _numeric_reference(s, first, size):
    base = 10
    if first < size and s[first] in 'xX':
        base = 16
        first += 1

    end = first
    code = 0
    while end < size:
        digit = _HEX_DIGITS.find(s[end])
        if digit >= 16:
            digit -= 6
        if not 0 <= digit < base:
            break
        # Once out of range, consume the rest of the digits without growing
        # the integer. Leading zeroes still count towards the decimal limit.
        if code <= _MAX_CODEPOINT:
            code = code * base + digit
        end += 1

    if end == first:
        return None
    if base == 10 and end - first > _MAX_DECIMAL_DIGITS:
        raise ValueError('decimal character reference exceeds 4300 digits')
    if end < size and s[end] == ';':
        end += 1
    return end, _numeric_character(code)


def _named_reference(s, first, size):
    end = first
    limit = min(size, first + _MAX_NAME_LENGTH)
    while end < limit:
        ch = s[end]
        if ch == ';':
            end += 1
            break
        if not ('a' <= ch <= 'z' or 'A' <= ch <= 'Z' or '0' <= ch <= '9'):
            break
        end += 1

    while end - first >= 2:
        replacement = _HTML5.get(s[first:end])
        if replacement is not None:
            return end, replacement
        end -= 1
    return None


def unescape(s):
    """Decode named and numeric HTML5 character references in one pass."""
    if '&' not in s:
        return s

    # Match against stored text after the public membership check, like
    # CPython's regex. The base conversion also strips subclass overrides.
    s = str.__str__(s)
    size = len(s)
    copied = 0
    parts = []
    start = s.find('&')
    while 0 <= start < size - 1:
        first = start + 1
        if s[first] == '#':
            match = _numeric_reference(s, first + 1, size)
        else:
            match = _named_reference(s, first, size)
        if match is not None:
            if copied != start:
                parts.append(s[copied:start])
            parts.append(match[1])
            copied = match[0]
            first = copied
        start = s.find('&', first)

    if not parts:
        return s
    if copied < size:
        parts.append(s[copied:])
    return ''.join(parts)
