from difflib import Match, SequenceMatcher, context_diff, unified_diff


class Key:
    def __init__(self, name):
        self.name = name

    def __hash__(self):
        return 7

    def __eq__(self, other):
        return self.name == other.name


class Sequence:
    def __init__(self, data):
        self.data = data

    def __len__(self):
        return len(self.data)

    def __iter__(self):
        return iter(self.data)

    def __getitem__(self, index):
        return self.data[index]


def test_junk_and_cache():
    seen = []
    space = Key(' ')
    letter = Key('a')

    def isjunk(value):
        seen.append(value)
        return value.name == ' '

    a = Sequence([space, letter, space])
    b = Sequence([letter, Key(' '), Key('a'), Key(' ')])
    matcher = SequenceMatcher(isjunk, a, b)
    assert seen == [letter, space]
    assert list(matcher.b2j.values()) == [[0, 2]]
    assert matcher.find_longest_match() == (1, 0, 2)

    assert matcher.quick_ratio() == 6 / 7
    counts = matcher.fullbcount
    blocks = matcher.get_matching_blocks()
    codes = matcher.get_opcodes()
    b.data[0] = Key('z')
    matcher.set_seq2(b)
    assert matcher.get_matching_blocks() is blocks
    assert matcher.get_opcodes() is codes
    assert matcher.quick_ratio() == 6 / 7
    matcher.set_seq1(Sequence(a.data[:]))
    assert matcher.get_matching_blocks() is not blocks
    assert matcher.get_opcodes() is not codes
    assert matcher.quick_ratio() == 6 / 7 and matcher.fullbcount is counts
    matcher.set_seq2(Sequence(b.data[:]))
    assert seen == [letter, space, b.data[0], space, letter]
    assert matcher.fullbcount is None
    assert matcher.find_longest_match() == (0, 1, 3)

    try:
        matcher.set_seq2([[]])
    except TypeError:
        pass
    else:
        raise AssertionError('unhashable second-sequence element')


class WatchedLines(Sequence):
    def __init__(self, data):
        Sequence.__init__(self, data)
        self.slices = []
        self.delta = None
        self.failure = None

    def __getitem__(self, index):
        if isinstance(index, slice):
            self.slices.append((index.start, index.stop))
            if self.delta is not None:
                try:
                    next(self.delta)
                except ValueError:
                    pass
                else:
                    raise AssertionError('reentrant next accepted')
            if self.failure is not None:
                raise self.failure
            return iter(self.data[index])
        return self.data[index]


def test_lazy_slices():
    old = WatchedLines(['stale', 'old1', 'old2'])
    new = WatchedLines(['start', 'new1', 'new2'])
    delta = unified_diff(old, new, lineterm='!')
    assert iter(delta) is delta
    old.delta = delta
    old.data[0] = 'start'
    assert next(delta) == '--- !'
    assert next(delta) == '+++ !'
    assert next(delta) == '@@ -1,3 +1,3 @@!'
    assert old.slices == [] and new.slices == []
    assert next(delta) == ' start'
    assert old.slices == [(0, 1)]
    old.data[1] = 'changed before delete slice'
    assert next(delta) == '-changed before delete slice'
    old.data[2] = 'changed after delete slice'
    new.data[1] = 'changed before insert slice'
    assert list(delta) == ['-old2', '+changed before insert slice', '+new2']
    assert old.slices == [(0, 1), (1, 3)] and new.slices == [(1, 3)]
    assert next(delta, None) is None


def test_terminal_errors():
    old = WatchedLines(['old'])
    old.failure = LookupError('slice failure')
    delta = unified_diff(old, ['new'])
    assert next(delta) == '--- \n'
    assert next(delta) == '+++ \n'
    assert next(delta) == '@@ -1 +1 @@\n'
    try:
        next(delta)
    except LookupError as exc:
        assert exc is old.failure
    else:
        raise AssertionError('missing slice error')
    assert next(delta, None) is None

    old.failure = StopIteration('slice failure')
    delta = unified_diff(old, ['new'])
    for i in range(3):
        next(delta)
    try:
        next(delta)
    except RuntimeError:
        assert next(delta, None) is None
    else:
        raise AssertionError('missing generator StopIteration conversion')

    delta = unified_diff(['keep\n', 'old', 2], ['keep\n', 'new', 3])
    for line in ('--- \n', '+++ \n', '@@ -1,3 +1,3 @@\n', ' keep\n', '-old'):
        assert next(delta) == line
    try:
        next(delta)
    except TypeError:
        assert next(delta, None) is None
    else:
        raise AssertionError('bad line did not fail on emission')


class InvalidLine:
    def __repr__(self):
        raise LookupError('representation failed')


class MatchSubclass(Match):
    @property
    def a(self):
        return 'override'


def test_match_repr():
    assert repr(MatchSubclass(1, 2, 3)) == 'MatchSubclass(a=1, b=2, size=3)'


class ChangingLine(Sequence):
    def __getitem__(self, index):
        if self.data:
            return self.data.pop()
        raise LookupError('diagnostic read failed')


def test_validation_callbacks():
    bad = InvalidLine()
    for delta in (unified_diff([bad], ['ok']),
                  unified_diff(ChangingLine([42]), ['ok']),
                  unified_diff([], [], lineterm=bad)):
        try:
            next(delta)
        except LookupError:
            assert next(delta, None) is None
        else:
            raise AssertionError('missing validation callback error')


def test_context_diff_lazy_slices():
    old = WatchedLines(['stale', 'old', 'z'])
    new = WatchedLines(['a', 'new', 'z'])
    delta = context_diff(old, new, n=0, lineterm='')
    assert iter(delta) is delta
    old.delta = delta
    old.data[0] = 'a'
    for line in ('*** ', '--- ', '***************', '*** 2 ****'):
        assert next(delta) == line
        assert old.slices == [] and new.slices == []
    old.data[1] = 'old before slice'
    assert next(delta) == '! old before slice'
    assert old.slices == [(1, 1), (1, 2)] and new.slices == []
    assert next(delta) == '--- 2 ----'
    assert old.slices == [(1, 1), (1, 2), (2, 2)] and new.slices == []
    new.data[1] = 'new before slice'
    assert list(delta) == ['! new before slice']
    assert new.slices == [(1, 1), (1, 2), (2, 2)]
    assert next(delta, None) is None

    unchanged = WatchedLines(['a', 'z'])
    unchanged.failure = LookupError('unchanged side was sliced')
    changed = ['a', 'b', 'z']
    assert list(context_diff(unchanged, changed))[-3:] == ['  a', '+ b', '  z']
    assert list(context_diff(changed, unchanged))[-4:] == [
        '  a', '- b', '  z', '--- 1,2 ----\n']
    assert unchanged.slices == []

    old = WatchedLines(['a', 'gone', 'm', 'z'])
    new = WatchedLines(['a', 'm', 'added', 'z'])
    delta = context_diff(old, new)
    assert list(delta)[4:] == [
        '  a', '- gone', '  m', '  z', '--- 1,4 ----\n',
        '  a', '  m', '+ added', '  z']
    assert old.slices == [(0, 1), (1, 2), (2, 3), (3, 4)]
    assert new.slices == [(0, 1), (1, 2), (2, 3), (3, 4)]


def test_context_diff_terminal_errors():
    old = WatchedLines(['old'])
    for case in ((LookupError('slice failure'), LookupError),
                 (StopIteration('slice failure'), RuntimeError)):
        failure = case[0]
        expected = case[1]
        old.failure = failure
        delta = context_diff(old, ['new'])
        for line in ('*** \n', '--- \n', '***************\n', '*** 1 ****\n'):
            assert next(delta) == line
        try:
            next(delta)
        except BaseException as exc:
            assert isinstance(exc, expected)
            if expected is LookupError:
                assert exc is failure
        else:
            raise AssertionError('missing context diff slice failure')
        assert next(delta, None) is None

    delta = context_diff(['keep', 'old', 2], ['keep', 'new', 3])
    for line in ('*** \n', '--- \n', '***************\n', '*** 1,3 ****\n',
                 '  keep', '! old'):
        assert next(delta) == line
    try:
        next(delta)
    except TypeError:
        assert next(delta, None) is None
    else:
        raise AssertionError('bad context line did not fail on emission')


test_junk_and_cache()
test_lazy_slices()
test_terminal_errors()
test_match_repr()
test_validation_callbacks()
test_context_diff_lazy_slices()
test_context_diff_terminal_errors()
