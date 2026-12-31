import unittest


class Failure(AssertionError):
    pass


class Case(unittest.TestCase):
    failureException = Failure

    def runTest(self):
        pass

    def fail(self, msg=None):
        events.append('fail')
        unittest.TestCase.fail(self, msg)


case = Case('runTest')
events = []
message = object()

assert case.assertSequenceEqual([1], (1,)) is None
assert case.assertSequenceEqual(seq2=(), seq1=[], seq_type=None) is None
assert case.assertSequenceEqual([1], [1], message, list) is None
assert case.assertSequenceEqual(seq1=(1,), seq2=(1,), msg=message,
                                seq_type=tuple) is None

for call in (
    (([],), {}),
    (([], []), {'seq1': []}),
    (([], [], None, None, None), {}),
):
    try:
        case.assertSequenceEqual(*call[0], **call[1])
    except TypeError:
        pass
    else:
        assert False


class Truth:
    def __init__(self, value, label):
        self.value = value
        self.label = label

    def __bool__(self):
        events.append(self.label)
        if isinstance(self.value, Exception):
            raise self.value
        return self.value


class Item:
    def __init__(self, unequal):
        self.unequal = unequal

    def __eq__(self, other):
        raise AssertionError('fallback should use !=')

    def __ne__(self, other):
        events.append('item ne')
        if isinstance(self.unequal, Exception):
            raise self.unequal
        if isinstance(self.unequal, Truth):
            return self.unequal
        return Truth(self.unequal, 'item truth')


class Sequence:
    def __init__(self, name, length=2, equal=False):
        self.name = name
        self.length = length
        self.equal = equal
        self.index_error = None
        self.unequal = False

    def __len__(self):
        events.append(self.name + ' len')
        if isinstance(self.length, Exception):
            raise self.length
        return self.length

    def __eq__(self, other):
        events.append(self.name + ' eq')
        if isinstance(self.equal, Exception):
            raise self.equal
        if isinstance(self.equal, Truth):
            return self.equal
        return Truth(self.equal, 'sequence truth')

    def __getitem__(self, index):
        events.append(self.name + ' get ' + str(index))
        if self.index_error is not None:
            raise self.index_error
        return Item(self.unequal)

    def __repr__(self):
        raise AssertionError('sequence repr is diagnostic only')


class Left(Sequence):
    pass


class Right(Sequence):
    pass


class Changing(Sequence):
    def __getitem__(self, index):
        self.__class__ = Right
        return Sequence.__getitem__(self, index)


def check(left, right, expected_events, expected_error=None, seq_type=None):
    events.clear()
    try:
        assert case.assertSequenceEqual(left, right, msg=message,
                                        seq_type=seq_type) is None
    except Failure as error:
        assert expected_error is Failure
        assert error.args[0] is message
    except Exception as error:
        assert error is expected_error
    else:
        assert expected_error is None
    assert events == expected_events


left = Left('left')
right = Right('right')
lengths = ['left len', 'right len']
equality = lengths + ['left eq', 'sequence truth']
first_items = ['left get 0', 'right get 0', 'item ne', 'item truth']
check(left, right, equality + first_items +
      ['left get 1', 'right get 1', 'item ne', 'item truth'])
check(Left('left', 0), Right('right', 0), equality)
check(Left('left', 1, True), right, equality, seq_type=Sequence)
check(left, right, equality + ['fail'], Failure, Sequence)
check(left, Left('right'), equality + ['fail'], Failure)
check(Left('left', 1), right, equality + ['fail'], Failure)

changing = Changing('left', 1)
check(changing, Right('right', 1), equality + first_items + ['fail'], Failure)
assert changing.__class__ is Right
changing = Changing('left', 1)
check(changing, Changing('right', 1), equality + ['fail'], Failure)
assert changing.__class__ is Changing

# A mismatch on either side is detected before any operand callback.
check(left, right, ['fail'], Failure, Left)
check(right, left, ['fail'], Failure, Left)


class RecordingCase(Case):
    def fail(self, msg=None):
        events.append(msg)


recording_case = RecordingCase('runTest')
for operands in ((left, right), (right, left), (right, right)):
    events.clear()
    assert recording_case.assertSequenceEqual(
        operands[0], operands[1], msg=message, seq_type=Left) is None
    assert len(events) == 1 and events[0] is message

for invalid_type in ((Sequence,), 42):
    events.clear()
    try:
        case.assertSequenceEqual(left, right, seq_type=invalid_type)
    except TypeError:
        pass
    else:
        assert False
    assert events == []

for caught in (TypeError('length'), NotImplementedError('length')):
    check(Left('left', caught), right, ['left len', 'fail'], Failure)
    check(left, Right('right', caught), lengths + ['fail'], Failure)
other = ValueError('length')
check(left, Right('right', other), lengths, other)
comparison = TypeError('sequence eq')
check(Left('left', 2, comparison), right, lengths + ['left eq'], comparison)
truth_error = NotImplementedError('sequence truth')
check(Left('left', 2, Truth(truth_error, 'sequence truth')), right,
      equality, truth_error)

for caught in (TypeError('item'), IndexError('item'), NotImplementedError('item')):
    left.index_error = caught
    check(left, right, equality + ['left get 0', 'fail'], Failure)
    left.index_error = None
    right.index_error = caught
    check(left, right, equality + ['left get 0', 'right get 0', 'fail'], Failure)
right.index_error = ValueError('item')
check(left, right, equality + ['left get 0', 'right get 0'], right.index_error)
right.index_error = None
left.unequal = IndexError('item ne')
check(left, right, equality + ['left get 0', 'right get 0', 'item ne'],
      left.unequal)
truth_error = TypeError('item truth')
left.unequal = Truth(truth_error, 'item truth')
check(left, right, equality + first_items, truth_error)
left.unequal = True
check(left, right, equality + first_items + ['fail'], Failure)
