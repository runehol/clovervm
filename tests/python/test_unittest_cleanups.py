# Python test set -- unittest instance cleanups
# Lifecycle scenarios adapted from CPython's
# Lib/test/test_unittest/test_runner.py at v3.14.10.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

import unittest


class RecordingResult(unittest.TestResult):
    def addFailure(self, case, entry):
        self.failures.append((case, entry[1] if isinstance(entry, tuple) else entry))
        case.events.append('failure')

    def addError(self, case, entry):
        self.errors.append((case, entry[1] if isinstance(entry, tuple) else entry))
        case.events.append('error')

    def addSuccess(self, case):
        case.events.append('success')

    def stopTest(self, case):
        case.events.append('stop')


class Case(unittest.TestCase):
    def __init__(self, phase):
        unittest.TestCase.__init__(self, 'test_named')
        self.phase = phase
        self.events = []
        self.first_error = ValueError('first cleanup error')
        self.last_error = ValueError('last cleanup error')
        self.failure = AssertionError('test or cleanup failure')

    def raise_error(self, error, label):
        self.events.append(label)
        raise error

    def add_more(self):
        self.events.append('register')
        self.addCleanup(self.events.append, 'new')

    def setUp(self):
        self.events.append('setup')
        self.addCleanup(self.add_more)
        if self.phase == 'setup':
            raise self.first_error
        if self.phase == 'manual setup':
            self.addCleanup(self.raise_error, self.first_error, 'early cleanup')
            assert self.doCleanups() is False

    def test_named(self):
        self.events.append('test')
        if self.phase == 'test':
            raise self.failure
        if self.phase == 'manual':
            self.addCleanup(self.raise_error, self.first_error, 'early cleanup')
            assert self.doCleanups() is False
            assert self.doCleanups() is False
            self.addCleanup(self.events.append, 'late')

    def tearDown(self):
        self.events.append('teardown')
        if self.phase == 'test':
            assert self.doCleanups() is True
        if self.phase == 'teardown':
            self.addCleanup(self.raise_error, self.last_error, 'last cleanup')
            self.addCleanup(self.raise_error, self.failure, 'asserting cleanup')
            self.addCleanup(self.raise_error, self.first_error, 'first cleanup')
            raise RuntimeError('teardown error')
        if self.phase == 'cleanup':
            self.addCleanup(self.raise_error, self.failure, 'asserting cleanup')
        if self.phase == 'interrupt':
            self.addCleanup(self.raise_error, KeyboardInterrupt(), 'interrupt')


def run_case(case, expected_events):
    result = RecordingResult()
    assert case.addCleanup(case.events.append, 'old') is None
    assert case.run(result) is result
    assert result.testsRun == 1
    assert case.events == expected_events
    assert case.doCleanups() is True
    assert result.wasSuccessful() == (case.phase == 'ok')
    return result


def check_lifecycle():
    run_case(Case('ok'),
             ['setup', 'test', 'teardown', 'register', 'new', 'old', 'success', 'stop'])
    case = Case('setup')
    result = run_case(case, ['setup', 'error', 'register', 'new', 'old', 'stop'])
    assert result.errors == [(case, case.first_error)]
    case = Case('test')
    result = run_case(
        case, ['setup', 'test', 'failure', 'teardown', 'register', 'new', 'old', 'stop'])
    assert result.failures == [(case, case.failure)]
    case = Case('teardown')
    result = run_case(
        case, ['setup', 'test', 'teardown', 'error', 'first cleanup', 'error',
               'asserting cleanup', 'failure', 'last cleanup', 'error',
               'register', 'new', 'old', 'stop'])
    assert result.failures == [(case, case.failure)]
    assert isinstance(result.errors[0][1], RuntimeError)
    assert result.errors[1:] == [(case, case.first_error), (case, case.last_error)]
    case = Case('cleanup')
    result = run_case(
        case, ['setup', 'test', 'teardown', 'asserting cleanup', 'failure',
               'register', 'new', 'old', 'stop'])
    assert result.errors == []
    assert result.failures == [(case, case.failure)]


def check_explicit_drains():
    case = Case('manual')
    result = run_case(
        case, ['setup', 'test', 'early cleanup', 'error', 'register', 'new', 'old',
               'teardown', 'late', 'stop'])
    assert result.errors == [(case, case.first_error)]
    case = Case('manual setup')
    result = run_case(
        case, ['setup', 'early cleanup', 'error', 'register', 'new', 'old', 'stop'])
    assert result.errors == [(case, case.first_error)]

    case = Case('ok')

    def record(value, *, self, function):
        case.events.append((value, self, function))

    def nested_drain():
        case.events.append('nested drain')
        assert case.doCleanups() is False
        case.events.append('nested return')

    case.addCleanup(case.events.append, 'older')
    assert case.addCleanup(None) is None
    assert case.addCleanup(record, 1, self=2, function=3) is None
    assert case.doCleanups() is False
    assert case.events == [(1, 2, 3), 'older']
    assert case.doCleanups() is True
    case.addCleanup(case.raise_error, ValueError(), 'nested error')
    case.addCleanup(nested_drain)
    assert case.doCleanups() is True
    assert case.events[-3:] == ['nested drain', 'nested error', 'nested return']
    try:
        case.addCleanup(function=record)
    except TypeError:
        pass
    else:
        assert False


def check_interrupt():
    case = Case('interrupt')
    result = RecordingResult()
    try:
        case.run(result)
    except KeyboardInterrupt:
        pass
    else:
        assert False
    assert case.events == ['setup', 'test', 'teardown', 'interrupt', 'stop']
    assert result.errors == []
    assert result.failures == []
    assert case.doCleanups() is True
    assert case.events[-2:] == ['register', 'new']


check_lifecycle()
check_explicit_drains()
check_interrupt()
