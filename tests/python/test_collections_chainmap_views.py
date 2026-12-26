from collections import ChainMap, UserDict
from urllib.parse import urlencode


def test_live_views():
    front = UserDict(shared='front', local='a b')
    back = {'back': 'yes', 'shared': 'back'}
    chain = ChainMap(front, back)
    keys = chain.keys()
    items = chain.items()
    values = chain.values()

    assert list(keys) == ['back', 'shared', 'local']
    assert list(items) == [('back', 'yes'), ('shared', 'front'), ('local', 'a b')]
    assert list(values) == ['yes', 'front', 'a b']
    assert ('shared', 'front') in items and ('shared', 'back') not in items
    assert 'front' in values and 'back' not in values
    assert urlencode(chain) == 'back=yes&shared=front&local=a+b'

    del chain['shared']
    back['added'] = 'new'
    assert 'added' in keys and 'missing' not in keys
    assert len(keys) == len(items) == len(values) == 4
    assert list(keys) == ['back', 'shared', 'added', 'local']
    assert ('shared', 'back') in items and ('missing', None) not in items
    assert 'back' in values and 'front' not in values

    chain.maps.reverse()
    assert list(keys) == ['local', 'back', 'shared', 'added']
    chain.maps = [{'replacement': 'now'}]
    assert len(keys) == len(items) == len(values) == 1
    assert list(keys) == ['replacement']
    assert list(items) == [('replacement', 'now')]
    assert list(values) == ['now']
    assert not ChainMap().keys()


class LookupErrors:
    def __iter__(self):
        return iter(('key',))

    def __contains__(self, key):
        return key == 'key'

    def __getitem__(self, key):
        if key == 'key':
            raise ValueError('failed lookup')
        raise StopIteration('stopped lookup')


class StopsOnLookup(LookupErrors):
    def __iter__(self):
        return iter(('stop',))


def test_lookup_errors():
    chain = ChainMap(LookupErrors(), {'key': 'shadowed'})
    assert 'key' in chain.keys()
    assert list(chain.keys()) == ['key']
    for iterator in (iter(chain.items()), iter(chain.values())):
        try:
            next(iterator)
            assert False
        except ValueError as error:
            assert error.args == ('failed lookup',)
        assert next(iterator, None) is None

    chain = ChainMap(StopsOnLookup())
    for iterator in (iter(chain.items()), iter(chain.values())):
        try:
            next(iterator)
            assert False
        except RuntimeError as error:
            assert error.args == ('generator raised StopIteration',)
        assert next(iterator, None) is None


def test_view_call_binding():
    chain = ChainMap()
    for method in (chain.keys, chain.items, chain.values):
        try:
            method(1)
            assert False
        except TypeError:
            pass
        try:
            method(extra=1)
            assert False
        except TypeError:
            pass


test_live_views()
test_lookup_errors()
test_view_call_binding()
