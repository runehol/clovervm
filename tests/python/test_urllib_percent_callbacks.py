from urllib import parse

# Safe normalization occurs after the initial empty shortcut and before payload
# consumption. Reentry has no shared quoter/decode cache to corrupt.
payload = bytearray(b'a b')
calls = []
class Safe:
    def __iter__(self):
        calls.append('iter')
        payload[0] = 99
        assert parse.quote_from_bytes(b'%', b'') == '%25'
        return iter([32])
assert parse.quote_from_bytes(payload, Safe()) == 'c b'
assert calls == ['iter']
assert parse.quote_from_bytes(b'', Safe()) == ''
assert calls == ['iter']

class Shrink:
    def __iter__(self):
        payload.clear()
        return iter([])
assert parse.quote_from_bytes(payload, Shrink()) == ''

class Failure(Exception):
    pass
class BadSafe:
    def __iter__(self):
        raise Failure('safe')
for i in range(20):
    try:
        parse.quote_from_bytes(b'a', BadSafe())
        assert False
    except Failure:
        pass
    assert parse.quote_from_bytes(b'%') == '%25'

# quote_plus retains the no-space shortcut and safe + space operation, including
# the bytearray path which always performs that addition.
assert parse.quote_plus(b'a', [47]) == 'a'
for raw in (b'a b', bytearray(b'a')):
    try:
        parse.quote_plus(raw, [47])
        assert False
    except TypeError:
        pass

payload = bytearray(b'a b')
class AddingSafe:
    def __add__(self, space):
        assert space == b' '
        payload[0] = 99
        assert parse.quote_plus('x y') == 'x+y'
        return b' '
assert parse.quote_plus(payload, AddingSafe()) == 'c+b'

# Warmed iterator lookup must observe replacing the class method.
class ChangingSafe:
    def __iter__(self):
        return iter([32])
safe = ChangingSafe()
for i in range(12):
    assert parse.quote_from_bytes(b'a b', safe) == 'a b'
def no_safe(self):
    return iter([])
ChangingSafe.__iter__ = no_safe
for i in range(12):
    assert parse.quote_from_bytes(b'a b', safe) == 'a%20b'


events = []
failure = Failure('value')


class Text(str):
    def __str__(self):
        return 'converted'

text = Text('original')


class Quote:
    def record(self, *args):
        events.append(args)
        if args[0] == 'key':
            assert parse.urlencode({'inner': 'a b'}) == 'inner=a+b'
        return 'q'


class Mapping:
    @property
    def items(self):
        events.append('items lookup')
        return self.pairs

    def pairs(self):
        events.append('items call')
        return iter([('key', [b'x', text]), ('empty', []), (text, text)])


class Expand:
    def __bool__(self):
        events.append('doseq')
        return True


class Fallback:
    def __len__(self):
        events.append('len')
        raise TypeError('scalar')

    def __str__(self):
        events.append('str')
        return 'fallback'


class BrokenIteration:
    def __len__(self):
        events.append('len')
        return 0

    def __iter__(self):
        events.append('iter')
        raise failure


def check_urlencode_callbacks():
    events.clear()
    quote = Quote().record
    assert parse.urlencode(Mapping(), Expand(), '/', 'E', 'R', quote) == 'q=q&q=q&q=q'
    assert events == ['items lookup', 'items lookup', 'items call', 'doseq',
                      ('key', '/', 'E', 'R'), (b'x', '/'), ('converted', '/', 'E', 'R'),
                      ('empty', '/', 'E', 'R'), ('converted', '/', 'E', 'R'),
                      (text, '/', 'E', 'R')]
    assert events[-1][0] is text

    events.clear()
    assert parse.urlencode([(b'k', Fallback())], True, quote_via=quote) == 'q=q'
    assert events == [(b'k', ''), 'len', 'str', ('fallback', '', None, None)]
    events.clear()
    try:
        parse.urlencode([('k', BrokenIteration())], True, quote_via=quote)
        assert False
    except Failure as error:
        assert error is failure
    assert events == [('k', '', None, None), 'len', 'iter']

    events.clear()
    for malformed in (('short',), ('long', 'a', 'b')):
        try:
            parse.urlencode([malformed], quote_via=quote)
            assert False
        except ValueError:
            pass
    assert events == []

    def fail_on_key(*args):
        events.append(args)
        raise failure

    try:
        parse.urlencode([('empty', [])], True, quote_via=fail_on_key)
        assert False
    except Failure as error:
        assert error is failure
    assert events == [('empty', '', None, None)]

    def fail_on_value(*args):
        events.append(args)
        if args[0] == 'value':
            raise failure
        return None

    events.clear()
    try:
        parse.urlencode([('key', 'value')], quote_via=fail_on_value)
        assert False
    except Failure as error:
        assert error is failure
    assert events == [('key', '', None, None), ('value', '', None, None)]


check_urlencode_callbacks()
