from urllib.parse import DefragResult, SplitResult, urldefrag, urljoin, urlsplit, urlunsplit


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


def check_defrag():
    result = urldefrag(url='HTTP://HoSt/a?#b#c')
    parts = ('http://HoSt/a?', 'b#c')
    assert result.__class__ is DefragResult
    assert isinstance(result, tuple)
    assert len(result) == 2 and tuple(iter(result)) == parts
    assert result == parts and parts == result
    assert hash(result) == hash(parts)
    assert result.url == result[0] == parts[0]
    assert result.fragment == result[-1] == parts[1]
    assert result.geturl() == 'http://HoSt/a?#b#c'
    display = "DefragResult(url='http://HoSt/a?', fragment='b#c')"
    assert repr(result) == display and str(result) == display
    assert DefragResult(fragment='b#c', url='http://HoSt/a?') == result
    assert DefragResult('HTTP://[bad', '').geturl() == 'HTTP://[bad'
    try:
        result.url = 'other'
    except AttributeError:
        pass
    else:
        assert False

    for url in ('', ' \tHTTP://HoSt/a?\n', 'HTTP://[bad', 'HTTP://[::1]',
                'HTTP://\u00e9', 'HTTP://h/a%23b'):
        result = urldefrag(url)
        assert result == (url, '') and result.geturl() == url

    for case in (
        (' \tHTTP://HoSt/a?\n#', ('http://HoSt/a?', ''), 'http://HoSt/a?'),
        ('#', ('', ''), ''),
        ('##', ('', '#'), '##'),
        ('?#', ('?', ''), '?'),
        ('//#', ('//', ''), '//'),
        ('FOO:///x#f', ('foo:///x', 'f'), 'foo:///x#f'),
        ('HTTP:#', ('http:', ''), 'http:'),
        ('HTTP:/x#', ('http:/x', ''), 'http:/x'),
        ('HTTP://h:bad/#f', ('http://h:bad/', 'f'), 'http://h:bad/#f'),
        ('/\u6f22?x#\u00e9', ('/\u6f22?x', '\u00e9'), '/\u6f22?x#\u00e9'),
    ):
        result = urldefrag(case[0])
        assert result == case[1] and result.geturl() == case[2]

    try:
        urldefrag('HTTP://[bad#')
    except ValueError:
        pass
    else:
        assert False
    for url in ('HTTP://[::1]#', 'HTTP://\u00e9#'):
        try:
            urldefrag(url)
        except NotImplementedError:
            pass
        else:
            assert False
    try:
        urldefrag(b'http://h/#f')
    except TypeError:
        pass
    else:
        assert False
    for arguments in ((), ('url', 'extra')):
        try:
            urldefrag(*arguments)
        except TypeError:
            pass
        else:
            assert False
    try:
        DefragResult(url='url')
    except TypeError:
        pass
    else:
        assert False


check_defrag()


class _FirstSplitOnly:
    def __init__(self):
        self.calls = 0

    def __bool__(self):
        self.calls += 1
        return self.calls == 1


def check_join():
    base = 'http://H/a/b?p#f'
    for case in (
        ('', base), (' ', base), ('//', base), ('HTTP:', base),
        ('child', 'http://H/a/child'), ('c//d', 'http://H/a/c/d'),
        ('/c//d', 'http://H/c//d'), ('////c', 'http://H//c'),
        ('/../../c', 'http://H/c'), ('c/..', 'http://H/a/'),
        ('../..', 'http://H/'), ('%2e/%2E%2E', 'http://H/a/%2e/%2E%2E'),
        ('child;x?x/../y#f/./g', 'http://H/a/child;x?x/../y#f/./g'),
        ('#', 'http://H/a/b?p#'), ('?', 'http://H/a/b?'),
        ('?#', 'http://H/a/b?#'), ('//#new', 'http://H/a/b?p#new'),
        ('Http:child', 'http://H/a/child'),
        (' HtTPS://Other/a/../b?#\n', ' HtTPS://Other/a/../b?#\n'),
        ('//U:p@Other:bad/a/../b?#', 'http://U:p@Other:bad/a/../b?#'),
        ('/\u00e9/\u6f22', 'http://H/\u00e9/\u6f22'),
    ):
        assert urljoin(base, case[0]) == case[1], case[0]

    assert urljoin(url='#new', base=base, allow_fragments=False) == 'http://H/a/#new'
    assert urljoin(base, '?x#frag', False) == 'http://H/a/b?x#frag'
    fragments = _FirstSplitOnly()
    assert urljoin(base, '', fragments) == base and fragments.calls == 0
    assert urljoin(base, '#new', fragments) == 'http://H/a/#new'
    assert fragments.calls == 2
    assert urljoin('file:///a/b', 'c') == 'file:///a/c'
    assert urljoin('file:/a/b', 'c') == 'file:/a/c'
    assert urljoin('http:a', 'b') == 'http:b'
    assert urljoin('x/y', '../../a') == 'a'
    assert urljoin('telnet://H/a', 'child') == 'child'
    assert urljoin('custom://H/a', '//Other/b') == '//Other/b'
    assert urljoin('http://H/a/', 'child') == 'http://H/a/child'
    assert urljoin('http://H/a', 'child') == 'http://H/child'

    for url in ('HTTP://[bad', 'HTTP://[::1]', 'HTTP://\u00e9'):
        assert urljoin('', url) is url
        assert urljoin(url, '') is url
    assert urljoin('http://H:bad/a/b', 'child') == 'http://H:bad/a/child'
    for case in (('http://[bad', 'https://H'), ('http://H', 'https://H]')):
        try:
            urljoin(case[0], case[1])
        except ValueError as error:
            assert str(error) == 'Invalid IPv6 URL'
        else:
            assert False
    for case in (('http://[::1]', 'https://H'), ('http://H', '//\u00e9'),
                 ('http://\u00e9', '//H')):
        try:
            urljoin(case[0], case[1])
        except NotImplementedError:
            pass
        else:
            assert False
    for args in ((), ('base',), ('base', 'url', True, 'extra'),
                 (b'', 'url'), ('base', b'url'), ('', None)):
        try:
            urljoin(*args)
        except TypeError:
            pass
        else:
            assert False


check_join()
