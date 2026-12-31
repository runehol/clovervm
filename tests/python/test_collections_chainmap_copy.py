# Independently written regression tests, checked against CPython 3.14.10.
import copy
from collections import ChainMap


def test_shallow_copy():
    value = []
    front = {'value': value}
    back = {'parent': 1}
    last = {}
    chain = ChainMap(front, back, last)

    for clone in (chain.copy(), chain.__copy__(), copy.copy(chain)):
        assert clone is not chain and clone.maps is not chain.maps
        assert clone.maps[0] is not front and clone['value'] is value
        assert clone.maps[1] is back and clone.maps[2] is last
        clone['local'] = 2
        assert 'local' not in front
        back['parent'] = 3
        assert clone['parent'] == 3
        clone.maps.pop()
        assert len(chain.maps) == 3


def test_hooks_and_binding():
    class CopyOverride(ChainMap):
        def copy(self):
            return 'method'

    class HookOverride(ChainMap):
        def __copy__(self):
            return 'hook'

    chain = CopyOverride()
    chain.__copy__ = lambda: 'instance hook'
    assert ChainMap.copy is ChainMap.__copy__
    assert chain.copy() == 'method'
    assert copy.copy(chain).__class__ is CopyOverride
    assert copy.copy(HookOverride()) == 'hook'
    assert ChainMap.copy(self=chain).__class__ is CopyOverride

    for call in (lambda: ChainMap().copy(1), lambda: ChainMap().copy(extra=1)):
        try:
            call()
        except TypeError:
            pass
        else:
            assert False


def test_empty_maps():
    chain = ChainMap()
    clone = chain.copy()
    assert clone.maps == [{}] and clone.maps[0] is not chain.maps[0]
    chain.maps.clear()
    try:
        copy.copy(chain)
    except IndexError:
        pass
    else:
        assert False


class ChangedChain(ChainMap):
    def __init__(self, *maps):
        raise AssertionError('constructor changed after copying began')


class ConstructorChain(ChainMap):
    def __init__(self, *maps):
        if maps:
            front = maps[0]
            front['events'].append('construct')
            if front['failure'] == 'construct':
                raise KeyError('constructor failed')
        ChainMap.__init__(self, *maps)


class CopyingFront:
    def __init__(self, chain, failure):
        self.chain = chain
        self.failure = failure
        self.events = []
        self.result = {'events': self.events, 'failure': failure}
        self.tail = {}

    def copy(self):
        self.events.append('copy')
        if self.failure == 'copy':
            raise ValueError('copy failed')
        self.chain.__class__ = ChangedChain
        self.chain.maps = Layers(self, 'new')
        return self.result


class Layers:
    def __init__(self, front, label):
        self.front = front
        self.label = label

    def __getitem__(self, key):
        front = self.front
        if key == 0:
            front.events.append(self.label + ' index')
            if front.failure == 'lookup':
                return object()
            return front
        assert key.start == 1 and key.stop is None and key.step is None
        front.events.append(self.label + ' slice')
        if front.failure == 'slice':
            raise RuntimeError('slice failed')
        return (front.tail,)


def test_callback_order():

    cases = (
        ('success', None, (), ['old index', 'copy', 'new slice', 'construct']),
        ('lookup', AttributeError, (), ['old index']),
        ('copy', ValueError, ('copy failed',), ['old index', 'copy']),
        ('slice', RuntimeError, ('slice failed',), ['old index', 'copy', 'new slice']),
        ('construct', KeyError, ('constructor failed',),
         ['old index', 'copy', 'new slice', 'construct']),
    )
    for case in cases:
        failure = case[0]
        expected_error = case[1]
        expected_args = case[2]
        expected_events = case[3]
        chain = ConstructorChain()
        front = CopyingFront(chain, failure)
        chain.maps = Layers(front, 'old')
        try:
            clone = copy.copy(chain)
        except Exception as error:
            assert error.__class__ is expected_error
            if expected_args:
                assert error.args == expected_args
        else:
            assert expected_error is None
            assert chain.__class__ is ChangedChain
            assert clone.__class__ is ConstructorChain
            assert clone.maps[0] is front.result and clone.maps[1] is front.tail
        assert front.events == expected_events


test_shallow_copy()
test_hooks_and_binding()
test_empty_maps()
test_callback_order()
