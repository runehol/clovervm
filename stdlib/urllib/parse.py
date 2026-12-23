# Portions adapted from CPython's Lib/urllib/parse.py, Python 3.14.10.
# Copyright (c) Python Software Foundation.
# Derived portions are licensed under the PSF License Agreement.
"""URL splitting, reconstruction, joining, fragment removal, and quoting.

URL splitting and joining accept text and support bracket-free ASCII authorities.
Percent conversion uses stored str/bytes/subclass payloads or builtin
bytearrays. Text encoding supports the VM's UTF-8/Latin-1 strict codecs.
"""

from builtins import (bytes as _bytes, bytearray as _bytearray, str as _str,
                      tuple as _tuple, isinstance as _isinstance,
                      len as _len, ord as _ord,
                      range as _range, slice as _slice, chr as _chr,
                      TypeError as _TypeError)
from collections import _pair

__all__ = ['quote_from_bytes', 'unquote_to_bytes', 'quote', 'quote_plus',
           'urlencode', 'urlsplit', 'urlunsplit', 'SplitResult', 'urldefrag',
           'DefragResult', 'urljoin']
_c0_or_space = ('\x00\x01\x02\x03\x04\x05\x06\x07\x08\x09\x0a\x0b\x0c\x0d\x0e\x0f' +
                '\x10\x11\x12\x13\x14\x15\x16\x17\x18\x19\x1a\x1b\x1c\x1d\x1e\x1f ')
_scheme_letters = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz'
_scheme_chars = _scheme_letters + '0123456789+-.'
_uses_relative = ('ftp', 'http', 'gopher', 'nntp', 'imap', 'wais', 'file',
                  'https', 'shttp', 'mms', 'prospero', 'rtsp', 'rtsps', 'rtspu',
                  'sftp', 'svn', 'svn+ssh', 'ws', 'wss')
_uses_netloc = ('ftp', 'http', 'gopher', 'nntp', 'telnet', 'imap', 'wais',
                'file', 'mms', 'https', 'shttp', 'snews', 'prospero', 'rtsp',
                'rtsps', 'rtspu', 'rsync', 'svn', 'svn+ssh', 'sftp', 'nfs',
                'git', 'git+ssh', 'ws', 'wss', 'itms-services')
_hex = '0123456789ABCDEF'
_unreserved = b'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~'


def _lower_ascii(text):
    # Byte lowercasing is independent of the process locale.
    return text.encode().lower().decode()


def _check_netloc(netloc):
    opening = netloc.find('[')
    closing = netloc.find(']')
    if (opening < 0) != (closing < 0):
        raise ValueError('Invalid IPv6 URL')
    if opening >= 0:
        host = netloc.rfind('@') + 1
        opening = netloc.find('[', host)
        if opening >= 0:
            closing = netloc.find(']', opening + 1)
            if opening != host or (0 <= closing < len(netloc) - 1 and
                                   netloc[closing + 1] != ':'):
                raise ValueError('Invalid IPv6 URL')
        raise NotImplementedError('bracketed URL authorities require IP address validation')
    if not netloc.isascii():
        raise NotImplementedError('non-ASCII URL authorities require NFKC validation')


class SplitResult(tuple):
    """Five URL components with derived authority properties."""

    def __new__(cls, scheme, netloc, path, query, fragment):
        scheme = _str.__str__(scheme)
        netloc = _str.__str__(netloc)
        path = _str.__str__(path)
        query = _str.__str__(query)
        fragment = _str.__str__(fragment)
        _check_netloc(netloc)
        return _tuple.__new__(cls, (scheme, netloc, path, query, fragment))

    @property
    def scheme(self):
        return _tuple.__getitem__(self, 0)

    @property
    def netloc(self):
        return _tuple.__getitem__(self, 1)

    @property
    def path(self):
        return _tuple.__getitem__(self, 2)

    @property
    def query(self):
        return _tuple.__getitem__(self, 3)

    @property
    def fragment(self):
        return _tuple.__getitem__(self, 4)

    @property
    def username(self):
        netloc = self.netloc
        at = netloc.rfind('@')
        if at < 0:
            return None
        colon = netloc.find(':', 0, at)
        if colon < 0:
            return netloc[:at]
        return netloc[:colon]

    @property
    def password(self):
        netloc = self.netloc
        at = netloc.rfind('@')
        if at < 0:
            return None
        colon = netloc.find(':', 0, at)
        if colon < 0:
            return None
        return netloc[colon + 1:at]

    @property
    def hostname(self):
        netloc = self.netloc
        start = netloc.rfind('@') + 1
        end = netloc.find(':', start)
        if end < 0:
            end = len(netloc)
        if start == end:
            return None
        percent = netloc.find('%', start, end)
        if percent < 0:
            return _lower_ascii(netloc[start:end])
        return _lower_ascii(netloc[start:percent]) + netloc[percent:end]

    @property
    def port(self):
        netloc = self.netloc
        colon = netloc.find(':', netloc.rfind('@') + 1)
        if colon < 0 or colon == len(netloc) - 1:
            return None
        text = netloc[colon + 1:]
        if not text.isdigit():
            raise ValueError('Port could not be cast to integer value as ' + repr(text))
        # The authority is ASCII. Reduce leading zeros before bounding int().
        digits = text.lstrip('0')
        if not digits:
            return 0
        if len(digits) <= 5:
            port = int(digits)
            if port <= 65535:
                return port
        raise ValueError('Port out of range 0-65535')

    def __repr__(self):
        return (self.__class__.__name__ + '(scheme=' + repr(self.scheme) +
                ', netloc=' + repr(self.netloc) + ', path=' + repr(self.path) +
                ', query=' + repr(self.query) + ', fragment=' +
                repr(self.fragment) + ')')

    def __str__(self):
        return repr(self)

    def geturl(self):
        return urlunsplit(self)


class DefragResult(tuple):
    """A URL without its fragment, and the removed fragment."""

    def __new__(cls, url, fragment):
        return _tuple.__new__(cls, (_str.__str__(url), _str.__str__(fragment)))

    @property
    def url(self):
        return _tuple.__getitem__(self, 0)

    @property
    def fragment(self):
        return _tuple.__getitem__(self, 1)

    def __repr__(self):
        return (self.__class__.__name__ + '(url=' + repr(self.url) +
                ', fragment=' + repr(self.fragment) + ')')

    def __str__(self):
        return repr(self)

    def geturl(self):
        if self.fragment:
            return self.url + '#' + self.fragment
        return self.url


def _remove_url_whitespace(text):
    for ch in '\t\r\n':
        if ch in text:
            text = text.replace(ch, '')
    return text


def urlsplit(url, scheme='', allow_fragments=True):
    """Split a text URL into scheme, netloc, path, query and fragment."""
    url = _str.__str__(url)
    scheme = _str.__str__(scheme)
    parts = _urlsplit(url, scheme, allow_fragments)
    return SplitResult(parts[0], parts[1] or '', parts[2],
                       parts[3] or '', parts[4] or '')


def _urlsplit(url, scheme, allow_fragments):
    url = _remove_url_whitespace(url.lstrip(_c0_or_space))
    scheme = _remove_url_whitespace(scheme.strip(_c0_or_space))
    allow_fragments = bool(allow_fragments)
    colon = url.find(':')
    if colon > 0 and url[0] in _scheme_letters:
        for i in range(1, colon):
            if url[i] not in _scheme_chars:
                break
        else:
            scheme = _lower_ascii(url[:colon])
            url = url[colon + 1:]

    # Keep explicit empty components distinguishable from absent components.
    netloc = None
    query = None
    fragment = None
    if url.startswith('//'):
        end = len(url)
        for ch in '/?#':
            pos = url.find(ch, 2)
            if 0 <= pos < end:
                end = pos
        netloc = url[2:end]
        url = url[end:]
    if allow_fragments:
        mark = url.find('#')
        if mark >= 0:
            fragment = url[mark + 1:]
            url = url[:mark]
    mark = url.find('?')
    if mark >= 0:
        query = url[mark + 1:]
        url = url[:mark]
    return scheme, netloc, url, query, fragment


def urlunsplit(components):
    """Recombine an iterable of five text URL components."""
    parts = _tuple(components)
    # CPython reads the scheme before checking the count, so empty input
    # raises IndexError.
    scheme = parts[0]
    if len(parts) != 5:
        raise ValueError('urlunsplit() requires five components')
    scheme = _str.__str__(scheme)
    netloc = _str.__str__(parts[1])
    path = _str.__str__(parts[2])
    query = _str.__str__(parts[3])
    fragment = _str.__str__(parts[4])
    if not netloc and not (scheme in _uses_netloc and (not path or path.startswith('/'))):
        netloc = None
    return _urlunsplit(scheme, netloc, path, query or None, fragment or None)


def _urlunsplit(scheme, netloc, path, query, fragment):
    if netloc is not None:
        if path and not path.startswith('/'):
            path = '/' + path
        path = '//' + netloc + path
    elif path.startswith('//'):
        path = '//' + path
    if scheme:
        path = scheme + ':' + path
    if query is not None:
        path += '?' + query
    if fragment is not None:
        path += '#' + fragment
    return path


def urljoin(base, url, allow_fragments=True):
    """Resolve a text URL against a base URL."""
    base_text = _str.__str__(base)
    url_text = _str.__str__(url)
    if not base_text:
        return url
    if not url_text:
        return base

    base_parts = _urlsplit(base_text, '', allow_fragments)
    base_scheme = base_parts[0]
    base_netloc = base_parts[1]
    if base_netloc is not None:
        _check_netloc(base_netloc)
    parts = _urlsplit(url_text, '', allow_fragments)
    netloc = parts[1]
    if netloc is not None:
        _check_netloc(netloc)

    scheme = parts[0] or base_scheme
    if scheme != base_scheme or (scheme and scheme not in _uses_relative):
        return url
    path = parts[2]
    query = parts[3]
    fragment = parts[4]
    if not scheme or scheme in _uses_netloc:
        if netloc:
            return _urlunsplit(scheme, netloc, path, query, fragment)
        netloc = base_netloc

    base_path = base_parts[2]
    if not path:
        if query is None:
            query = base_parts[3]
            if fragment is None:
                fragment = base_parts[4]
        return _urlunsplit(scheme, netloc, base_path, query, fragment)

    absolute_path = path.startswith('/')
    segments = path.split('/')
    if not absolute_path:
        directories = base_path.split('/')
        if directories[-1]:
            directories.pop()
        segments = directories + segments

    resolved = []
    last = len(segments) - 1
    for i in range(last + 1):
        segment = segments[i]
        # Relative merging drops redundant slashes but keeps the endpoints.
        if not segment and not absolute_path and 0 < i < last:
            continue
        if segment == '..':
            if resolved:
                resolved.pop()
        elif segment != '.':
            resolved.append(segment)
    if segments[-1] in ('.', '..'):
        resolved.append('')
    return _urlunsplit(scheme, netloc, '/'.join(resolved) or '/', query, fragment)


def urldefrag(url):
    """Return the text URL without its fragment and the removed fragment."""
    url = _str.__str__(url)
    if '#' not in url:
        return DefragResult(url, '')
    parts = _urlsplit(url, '', True)
    netloc = parts[1]
    if netloc is not None:
        _check_netloc(netloc)
    return DefragResult(_urlunsplit(parts[0], netloc, parts[2], parts[3], None),
                        parts[4])


def _binary(data):
    if data.__class__ is _bytes:
        return data
    if _isinstance(data, _bytearray):
        return _bytes(data)
    return _bytes.__getitem__(data, _slice(None))


def _safe_bytes(safe):
    values = []
    if _isinstance(safe, _str):
        # This API needs ASCII filtering, not an ASCII codec or error handler.
        for i in _range(_str.__len__(safe)):
            ch = _ord(_str.__getitem__(safe, i))
            if ch < 128:
                values.append(ch)
    else:
        for ch in safe:
            if ch < 128:
                values.append(ch)
    return _bytes(values)


def quote_from_bytes(bs, safe='/'):
    """Percent-encode bytes or bytearray, returning an ASCII string."""
    if not (_isinstance(bs, _bytes) or _isinstance(bs, _bytearray)):
        raise _TypeError('quote_from_bytes() expected bytes')
    if _isinstance(bs, _bytearray):
        size = _bytearray.__len__(bs)
    else:
        size = _bytes.__len__(bs)
    if not size:
        return ''
    safe = _safe_bytes(safe)
    # Safe iterators may mutate or reenter. Consume the payload afterwards.
    data = _binary(bs)
    allowed = []
    for i in _range(256):
        allowed.append(False)
    for ch in _unreserved:
        allowed[ch] = True
    for ch in safe:
        allowed[ch] = True
    result = []
    for ch in data:
        if allowed[ch]:
            result.append(_chr(ch))
        else:
            result.append('%' + _hex[ch >> 4] + _hex[ch & 15])
    return ''.join(result)


def quote(string, safe='/', encoding=None, errors=None):
    """Percent-encode text (UTF-8/Latin-1 strict) or binary data."""
    if _isinstance(string, _str):
        if not _str.__len__(string):
            return string
        if encoding is None:
            encoding = 'utf-8'
        if errors is None:
            errors = 'strict'
        string = _str.encode(string, encoding, errors)
    else:
        if encoding is not None:
            raise _TypeError("quote() doesn't support 'encoding' for bytes")
        if errors is not None:
            raise _TypeError("quote() doesn't support 'errors' for bytes")
    return quote_from_bytes(string, safe)


def quote_plus(string, safe='', encoding=None, errors=None):
    """Percent-encode, using '+' for spaces and no default safe slash."""
    if _isinstance(string, _str):
        plain = _str.__getitem__(string, _slice(None))
        if ' ' not in plain:
            return quote(string, safe, encoding, errors)
    elif _isinstance(string, _bytes):
        if b' ' not in _binary(string):
            return quote(string, safe, encoding, errors)
    if _isinstance(safe, _str):
        space = ' '
    else:
        space = b' '
    return quote(string, safe + space, encoding, errors).replace(' ', '+')


def _quote_query_component(value, safe, encoding, errors, quote_via):
    if _isinstance(value, _bytes):
        return quote_via(value, safe)
    return quote_via(_str(value), safe, encoding, errors)


def urlencode(query, doseq=False, safe='', encoding=None, errors=None,
              quote_via=quote_plus):
    """Encode a mapping or sequence of pairs as an ordered URL query string."""
    if hasattr(query, 'items'):
        query = query.items()
    else:
        try:
            if _len(query) and not _isinstance(query[0], _tuple):
                raise _TypeError
        except _TypeError:
            raise _TypeError('not a valid non-string sequence or mapping object')

    result = []
    expand = bool(doseq)
    for item in query:
        pair = _pair(item)
        key = _quote_query_component(pair[0], safe, encoding, errors, quote_via)
        value = pair[1]
        if not expand or _isinstance(value, _bytes):
            quoted = _quote_query_component(value, safe, encoding, errors, quote_via)
            result.append(key + '=' + quoted)
        elif _isinstance(value, _str):
            quoted = quote_via(value, safe, encoding, errors)
            result.append(key + '=' + quoted)
        else:
            # Any successful length check selects iteration, including zero.
            try:
                _len(value)
            except _TypeError:
                quoted = _quote_query_component(value, safe, encoding, errors, quote_via)
                result.append(key + '=' + quoted)
            else:
                for element in value:
                    quoted = _quote_query_component(element, safe, encoding, errors, quote_via)
                    result.append(key + '=' + quoted)
    return '&'.join(result)


def _digit(ch):
    if 48 <= ch <= 57:
        return ch - 48
    if 65 <= ch <= 70:
        return ch - 55
    if 97 <= ch <= 102:
        return ch - 87
    return -1


def unquote_to_bytes(string):
    """Decode valid percent escapes, leaving other bytes unchanged."""
    if _isinstance(string, _str):
        data = _str.encode(string, 'utf-8', 'strict')
    elif _isinstance(string, _bytes) or _isinstance(string, _bytearray):
        data = _binary(string)
    else:
        # Match ordinary invalid-input AttributeErrors without accepting a
        # general split/conversion protocol.
        string.split
        raise _TypeError('unquote_to_bytes() expected str, bytes or bytearray')
    if b'%' not in data:
        return data
    if _isinstance(string, _bytearray):
        # CPython 3.14.10 hashes bytearray slices in its hex lookup, raising
        # even for malformed/incomplete escapes. Preserve that public error.
        raise _TypeError("cannot use 'bytearray' as a dict key (unhashable type: 'bytearray')")
    result = []
    i = 0
    size = _len(data)
    while i < size:
        if data[i] == 37 and i + 2 < size:
            high = _digit(data[i + 1])
            low = _digit(data[i + 2])
            if high >= 0 and low >= 0:
                result.append(high * 16 + low)
                i += 3
                continue
        result.append(data[i])
        i += 1
    return _bytes(result)
