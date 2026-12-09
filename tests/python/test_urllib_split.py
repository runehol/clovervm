from urllib.parse import SplitResult, urlsplit, urlunsplit


parts = ('http', 'U:S:x@A@ExAmPlE%ZoNe:00080', '/a;b', 'x=%2F', 'f')
result = urlsplit(url='HTtP://U:S:x@A@ExAmPlE%ZoNe:00080/a;b?x=%2F#f')
assert result.__class__ is SplitResult
assert isinstance(result, tuple)
assert result == parts and parts == result
assert hash(result) == hash(parts)
assert len(result) == 5 and result[-1] == 'f'
assert result[2:4] == ('/a;b', 'x=%2F')
assert tuple(iter(result)) == parts
assert result.scheme == 'http'
assert result.netloc == parts[1]
assert result.path == '/a;b'
assert result.query == 'x=%2F'
assert result.fragment == 'f'
assert result.username == 'U'
assert result.password == 'S:x@A'
assert result.hostname == 'example%ZoNe'
assert result.port == 80
assert result.geturl() == 'http://U:S:x@A@ExAmPlE%ZoNe:00080/a;b?x=%2F#f'
display = "SplitResult(scheme='http', netloc='h', path='/x', query='', fragment='')"
assert repr(urlsplit('http://h/x')) == display
assert str(urlsplit('http://h/x')) == display
assert SplitResult('http', 'h', path='/x', query='', fragment='') == urlsplit('http://h/x')
try:
    result.path = 'other'
except AttributeError:
    pass
else:
    assert False

assert urlsplit('') == ('', '', '', '', '')
assert urlsplit('x/y:z') == ('', '', 'x/y:z', '', '')
assert urlsplit('9h:x') == ('', '', '9h:x', '', '')
assert urlsplit('\u00e9:x') == ('', '', '\u00e9:x', '', '')
assert urlsplit('A+9.Z-:x') == ('a+9.z-', '', 'x', '', '')
assert urlsplit('IMAP://I%Zone').scheme == 'imap'
assert urlsplit('IMAP://I%Zone').hostname == 'i%Zone'
assert urlsplit('relative', scheme=' \x1f H\tTTP \x00') == ('HTTP', '', 'relative', '', '')
assert urlsplit('\x00\x1f H\tT\rTP://H\nOST/p \x00 ') == ('http', 'HOST', '/p \x00 ', '', '')
assert urlsplit('\x7fhttp://H') == ('', '', '\x7fhttp://H', '', '')
assert urlsplit('\u00a0http://H') == ('', '', '\u00a0http://H', '', '')
assert urlsplit('//h/\u00e9?\u2100#\u6f22') == ('', 'h', '/\u00e9', '\u2100', '\u6f22')
assert urlsplit('//h#f?g', allow_fragments=False) == ('', 'h', '#f', 'g', '')
assert urlsplit('a?b#c?d', '', False) == ('', '', 'a', 'b#c?d', '')
assert urlsplit('a?b#c?d') == ('', '', 'a', 'b', 'c?d')
assert urlsplit('//h/a?second?third#one#two') == ('', 'h', '/a', 'second?third', 'one#two')

empty = urlsplit('//:@HOST:')
assert empty.username == '' and empty.password == ''
assert empty.hostname == 'host' and empty.port is None
empty = urlsplit('//user@')
assert empty.username == 'user' and empty.password is None and empty.hostname is None
empty = urlsplit('/p')
assert empty.username is None and empty.password is None and empty.hostname is None
assert urlsplit('//h:0').port == 0
assert urlsplit('//h:65535').port == 65535
for port in ('65536', '+1', '-1', '1:2', '99x', '99999999x', '%30', ' 1'):
    bad = urlsplit('//H:' + port)
    assert bad.hostname == 'h'
    assert bad.geturl() == '//H:' + port
    try:
        bad.port
    except ValueError as error:
        if port == '65536':
            assert str(error) == 'Port out of range 0-65535'
        else:
            assert str(error) == 'Port could not be cast to integer value as ' + repr(port)
    else:
        assert False

assert urlsplit('http://h/x?#').geturl() == 'http://h/x'
assert urlsplit('http:/x').geturl() == 'http:///x'
assert urlsplit('http:').geturl() == 'http://'
assert urlsplit('http:x').geturl() == 'http:x'
assert urlsplit('private:///x').geturl() == 'private:/x'
assert urlsplit('////x').geturl() == '////x'
assert urlunsplit(components=iter(('HTTP', '', '/x', '', ''))) == 'HTTP:/x'
assert urlunsplit(['http', 'h', 'relative', 'q', 'f']) == 'http://h/relative?q#f'
assert urlunsplit(('http', '[::1]', '/x', '', '')) == 'http://[::1]/x'
assert urlunsplit(('http', '\u00e9', '/x', '', '')) == 'http://\u00e9/x'


class Components:
    def __iter__(self):
        return iter(urlsplit('http://host/x#f'))


assert urlunsplit(Components()) == 'http://host/x#f'
try:
    urlunsplit(iter(()))
except IndexError:
    pass
else:
    assert False
for wrong_count in ([''], ['', '', '', '', '', '']):
    try:
        urlunsplit(iter(wrong_count))
    except ValueError:
        pass
    else:
        assert False
try:
    urlunsplit(('', '', b'path', '', ''))
except TypeError:
    pass
else:
    assert False
try:
    urlsplit(b'http://host/x')
except TypeError:
    pass
else:
    assert False

for url in ('//[::1', '//h]', '//x[::1]', '//[::1]tail', '//]v1.local['):
    try:
        urlsplit(url)
    except ValueError as error:
        assert str(error) == 'Invalid IPv6 URL'
    else:
        assert False
for url in ('//[::1]:bad', '//[FE80::A%Zone]', '//[V1.x]', '//[192.0.2.1]',
            '//[user]@host', '//b\u00fccher.example', '//h:\uff11', '//h\uff1a80',
            '//x\u2100y', '//user\uff20other@host'):
    try:
        urlsplit(url)
    except NotImplementedError:
        pass
    else:
        assert False
try:
    SplitResult('http', '[::1]', '/', '', '')
except NotImplementedError:
    pass
else:
    assert False
