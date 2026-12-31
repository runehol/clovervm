# Selected cases adapted from CPython's Lib/test/test_difflib.py at v3.14.10.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

from difflib import Match, SequenceMatcher, context_diff, get_close_matches, unified_diff


def test_matching():
    match = Match(a=1, b=2, size=3)
    assert (match.a, match.b, match.size) == (1, 2, 3)
    assert match == (1, 2, 3) and hash(match) == hash((1, 2, 3))
    assert repr(match) == 'Match(a=1, b=2, size=3)'
    matcher = SequenceMatcher(a='tide', b='diet')
    assert matcher.find_longest_match() == Match(0, 3, 1)
    assert matcher.ratio() == 0.25
    assert SequenceMatcher(a='diet', b='tide').ratio() == 0.5
    assert SequenceMatcher(a='aba', b='aba-aba').find_longest_match() == (0, 0, 3)
    matcher = SequenceMatcher(a='foo bar', b='foo baz bar')
    assert matcher.find_longest_match(alo=2, blo=4) == (3, 7, 4)
    assert matcher.find_longest_match(bhi=5, blo=1) == (1, 1, 4)
    matcher = SequenceMatcher(a='qabxcd', b='abycdf')
    assert matcher.get_matching_blocks() == [(1, 0, 2), (4, 3, 2), (6, 6, 0)]
    assert matcher.get_opcodes() == [
        ('delete', 0, 1, 0, 0), ('equal', 1, 3, 0, 2),
        ('replace', 3, 4, 2, 3), ('equal', 4, 6, 3, 5), ('insert', 6, 6, 5, 6)]
    assert matcher.ratio() <= matcher.quick_ratio()
    assert matcher.quick_ratio() <= matcher.real_quick_ratio()

    empty = SequenceMatcher()
    assert empty.get_matching_blocks() == [Match(0, 0, 0)]
    assert empty.ratio() == empty.quick_ratio() == empty.real_quick_ratio() == 1.0
    assert list(empty.get_grouped_opcodes()) == []


def test_popular():
    before = ['x', 'x', 'x', 'x']
    for i in range(195):
        before.append(i)
    after = before + ['y']
    boundary = ['x', 'x', 'x']
    for i in range(197):
        boundary.append(i)
    assert SequenceMatcher(a=(), b=before).b2j['x'] == [0, 1, 2, 3]
    assert 'x' not in SequenceMatcher(a=(), b=after).b2j
    assert 'x' in SequenceMatcher(a=(), b=boundary).b2j
    assert 'x' in SequenceMatcher(a=(), b=after, autojunk=False).b2j
    repeated = []
    for i in range(100):
        repeated.append('d')
    assert SequenceMatcher(None, repeated + repeated, ['a'] + repeated + repeated).ratio() == 0.0
    matcher = SequenceMatcher(None, 'dabcd', repeated + ['a', 'b', 'c'] + repeated)
    assert matcher.find_longest_match() == (0, 99, 5)


class PopularKey:
    def __init__(self):
        self.hashes = None

    def __hash__(self):
        if self.hashes is not None:
            self.hashes += 1
            if self.hashes == 2:
                raise LookupError('popular key hash failed')
        return 7


class PopularSequence(list):
    def __len__(self):
        self[0].hashes = 0
        return list.__len__(self)


def test_popular_callbacks():
    key = PopularKey()
    seq = PopularSequence()
    for i in range(200):
        seq.append(key)
    try:
        SequenceMatcher(b=seq)
    except LookupError:
        assert key.hashes == 2
    else:
        raise AssertionError('missing popular key hash error')


def test_groups():
    matcher = SequenceMatcher(a='aQbRcSd', b='aXbYcZd')
    codes = matcher.get_opcodes()
    groups = matcher.get_grouped_opcodes(0)
    assert iter(groups) is groups
    assert codes[0] == ('equal', 0, 1, 0, 1)
    assert next(groups) == [('equal', 1, 1, 1, 1), ('replace', 1, 2, 1, 2),
                            ('equal', 2, 2, 2, 2)]
    assert matcher.get_opcodes() is codes
    assert codes[0] == ('equal', 1, 1, 1, 1)
    assert codes[-1] == ('equal', 6, 6, 6, 6)
    assert len(list(groups)) == 2
    marker = object()
    assert next(groups, marker) is marker


def test_close_matches():
    choices = iter(['aa', 'bb', 'ac', 'ba'])
    assert get_close_matches('ab', choices, n=2, cutoff=0.5) == ['bb', 'ba']
    assert get_close_matches('appel', ['ape', 'apple', 'peach', 'puppy']) == ['apple', 'ape']
    assert get_close_matches((1, 2), [(1, 3), (3, 2), (1, 2)]) == [(1, 2)]
    assert get_close_matches('a', ['a'], n=True) == ['a']
    assert get_close_matches('a', ['a'], n=1.0) == ['a']
    for count in (0, -1):
        try:
            get_close_matches(None, None, n=count)
        except ValueError:
            pass
        else:
            raise AssertionError('invalid count')
    for cutoff in (-0.1, 1.1, float('nan')):
        try:
            get_close_matches(None, None, cutoff=cutoff)
        except ValueError:
            pass
        else:
            raise AssertionError('invalid cutoff')


def test_unified_diff():
    assert list(unified_diff([], [])) == []
    assert list(unified_diff(['x', 2], ['x', 2])) == []
    assert list(unified_diff([], ['x\n'], n=0, lineterm='')) == [
        '--- ', '+++ ', '@@ -0,0 +1 @@', '+x\n']
    assert list(unified_diff(['x\r\n'], [], 'old', 'new', fromfiledate='date',
                             lineterm='!')) == [
        '--- old\tdate!', '+++ new!', '@@ -1 +0,0 @@!', '-x\r\n']
    assert list(unified_diff(['a\n', 'b', 'c', 'd\n', 'e'], ['a\n', 'B', 'c', 'd\n', 'E'],
                             n=0)) == [
        '--- \n', '+++ \n', '@@ -2 +2 @@\n', '-b', '+B',
        '@@ -5 +5 @@\n', '-e', '+E']
    for inputs in ((['x'], [b'x']), ('', []), ([], 'x')):
        delta = unified_diff(inputs[0], inputs[1])
        try:
            next(delta)
        except TypeError:
            assert next(delta, None) is None
        else:
            raise AssertionError('first advance accepted non-text input')
    delta = unified_diff([], [], lineterm=None)
    try:
        next(delta)
    except TypeError:
        assert next(delta, None) is None
    else:
        raise AssertionError('first advance accepted non-text lineterm')


def test_context_diff():
    assert list(context_diff([], [])) == []
    assert list(context_diff(['x', 2], ['x', 2])) == []
    assert list(context_diff([], ['x\n'], '', '', '', '', 0, '')) == [
        '*** ', '--- ', '***************', '*** 0 ****', '--- 1 ----', '+ x\n']
    assert list(context_diff(a=('a', 'x\r\n'), b=('a',), n=0, lineterm='!')) == [
        '*** !', '--- !', '***************!', '*** 2 ****!', '- x\r\n', '--- 1 ----!']
    assert list(context_diff(['a', 'c'], ['a', 'b', 'c'])) == [
        '*** \n', '--- \n', '***************\n', '*** 1,2 ****\n',
        '--- 1,3 ----\n', '  a', '+ b', '  c']
    assert list(context_diff(['a', 'b', 'c'], ['a', 'c'])) == [
        '*** \n', '--- \n', '***************\n', '*** 1,3 ****\n',
        '  a', '- b', '  c', '--- 1,2 ----\n']
    assert list(context_diff(['a', 'b', 'c', 'd', 'e'], ['a', 'B', 'c', 'd', 'E'],
                             'old', 'new', 'D', tofiledate='T', n=0, lineterm='!')) == [
        '*** old\tD!', '--- new\tT!', '***************!', '*** 2 ****!', '! b',
        '--- 2 ----!', '! B', '***************!', '*** 5 ****!', '! e',
        '--- 5 ----!', '! E']
    assert list(context_diff(['a\n', 'b', 'c'], ['a\n', 'B', 'c'])) == [
        '*** \n', '--- \n', '***************\n', '*** 1,3 ****\n', '  a\n', '! b',
        '  c', '--- 1,3 ----\n', '  a\n', '! B', '  c']
    assert list(context_diff(['a', 'b'], ['a', 'B'], n=-1)) == [
        '*** \n', '--- \n', '***************\n', '*** 3 ****\n', '--- 3 ----\n',
        '***************\n', '*** 2 ****\n', '! b', '--- 2 ----\n', '! B']

    try:
        context_diff([])
    except TypeError:
        pass
    else:
        raise AssertionError('missing required argument accepted')
    try:
        context_diff([], [], extra='')
    except TypeError:
        pass
    else:
        raise AssertionError('unknown keyword accepted')

    for delta in (context_diff(['x'], [b'x']), context_diff('', []),
                  context_diff([], [], fromfiledate=b'date'),
                  context_diff([], [], lineterm=None), context_diff([], [], n=None)):
        try:
            next(delta)
        except TypeError:
            assert next(delta, None) is None
        else:
            raise AssertionError('invalid context diff input accepted')


test_matching()
test_popular()
test_popular_callbacks()
test_groups()
test_close_matches()
test_unified_diff()
test_context_diff()
