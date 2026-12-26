from difflib import Match, SequenceMatcher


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


class MatchSubclass(Match):
    @property
    def a(self):
        return 'override'


def test_match_repr():
    assert repr(MatchSubclass(1, 2, 3)) == 'MatchSubclass(a=1, b=2, size=3)'


test_junk_and_cache()
test_match_repr()
