# Lifecycle scenarios adapted from CPython's
# Lib/test/test_unittest/test_skipping.py at v3.14.10.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

import unittest


class RenderedSkip(unittest.SkipTest):
    def __str__(self):
        return 'rendered'


class UnrenderableSkip(unittest.SkipTest):
    def __str__(self):
        raise ValueError('reason conversion')


class Case(unittest.TestCase):
    def __init__(self, phase='test'):
        unittest.TestCase.__init__(self, 'test_case')
        self.phase = phase
        self.events = []

    def setUp(self):
        self.events.append('setup')
        self.addCleanup(self.events.append, 'older cleanup')
        if self.phase == 'setup':
            self.skipTest(reason=23)

    def test_case(self):
        self.events.append('test')
        if self.phase in ('test', 'mixed'):
            raise RenderedSkip('original')
        if self.phase == 'bad reason':
            raise UnrenderableSkip()
        if self.phase == 'manual':
            self.addCleanup(self.skipTest, 'early cleanup')
            assert self.doCleanups() is False

    def tearDown(self):
        self.events.append('teardown')
        if self.phase in ('cleanup', 'mixed'):
            self.addCleanup(self.skipTest, 'cleanup')
        if self.phase == 'teardown':
            raise unittest.SkipTest()
        if self.phase == 'mixed':
            self.addCleanup(self.fail, 'cleanup failure')
            raise ValueError('teardown error')


class LegacyResult:
    def startTest(self, case):
        case.events.append('start')

    def stopTest(self, case):
        case.events.append('stop')

    def addSuccess(self, case):
        case.events.append('success')


class RecordingResult(unittest.TestResult):
    def startTest(self, case):
        case.events.append('start')
        unittest.TestResult.startTest(self, case)

    def stopTest(self, case):
        case.events.append('stop')

    def addSkip(self, case, reason):
        case.events.append(('skip', reason))
        unittest.TestResult.addSkip(self, case, reason)

    def addError(self, case, error):
        case.events.append('error')
        unittest.TestResult.addError(self, case, error)

    def addFailure(self, case, error):
        case.events.append('failure')
        unittest.TestResult.addFailure(self, case, error)


for entry in (
    ('setup', ['23'], ['setup', ('skip', '23')]),
    ('test', ['rendered'], ['setup', 'test', ('skip', 'rendered'), 'teardown']),
    ('teardown', [''], ['setup', 'test', 'teardown', ('skip', '')]),
    ('cleanup', ['cleanup'], ['setup', 'test', 'teardown', ('skip', 'cleanup')]),
    ('mixed', ['rendered', 'cleanup'],
     ['setup', 'test', ('skip', 'rendered'), 'teardown', 'error',
      'failure', ('skip', 'cleanup')]),
    ('manual', ['early cleanup'],
     ['setup', 'test', ('skip', 'early cleanup'), 'older cleanup', 'teardown']),
):
    phase = entry[0]
    reasons = entry[1]
    events = entry[2]
    case = Case(phase)
    if phase == 'test':
        case.failureException = unittest.SkipTest
    result = RecordingResult()
    assert case.run(result) is result
    tail = ['stop'] if phase == 'manual' else ['older cleanup', 'stop']
    assert case.events == ['start'] + events + tail
    expected_skips = []
    for reason in reasons:
        expected_skips.append((case, reason))
    assert result.skipped == expected_skips
    assert result.testsRun == 1
    assert result.successes == []
    assert result.wasSuccessful() == (phase != 'mixed')
    if phase == 'mixed':
        assert str(result.errors[0][1]) == 'teardown error'
        assert str(result.failures[0][1]) == 'cleanup failure'
    else:
        assert result.errors == result.failures == []

case = Case()
result = case.run()
assert result.skipped == [(case, 'rendered')]
assert result.testsRun == 1 and result.wasSuccessful()

marker = object()
other = unittest.TestResult()
assert other.addSkip(test=case, reason=marker) is None
assert other.skipped == [(case, marker)]
assert result.skipped == [(case, 'rendered')]
assert other.testsRun == 0 and other.wasSuccessful()

for override in (False, True):
    case = Case()
    result = LegacyResult()
    if override:
        result.addSkip = None
    assert case.run(result) is result
    assert case.events == ['start', 'setup', 'test', 'success', 'teardown',
                           'older cleanup', 'stop']


def reject_skip(case, reason):
    case.events.append(('reject', reason))
    raise AttributeError('skip callback')


case = Case()
result = LegacyResult()
result.addSkip = reject_skip
try:
    case.run(result)
except AttributeError as error:
    assert str(error) == 'skip callback'
else:
    assert False
assert case.events == ['start', 'setup', 'test', ('reject', 'rendered'), 'stop']

case = Case('bad reason')
try:
    case.run(LegacyResult())
except ValueError as error:
    assert str(error) == 'reason conversion'
else:
    assert False
assert case.events == ['start', 'setup', 'test', 'stop']

case = Case()
case.addCleanup(case.events.append, 'older cleanup')
case.addCleanup(case.skipTest, 'newer cleanup')
case.addCleanup(case.events.append, 'newest cleanup')
assert case.doCleanups() is False
assert case.events == ['newest cleanup', 'older cleanup']
assert case.doCleanups() is True
