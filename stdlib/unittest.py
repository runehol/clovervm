# Lifecycle and assertion behavior adapted from CPython Lib/unittest/case.py
# at v3.14.5 and v3.14.10, and Lib/unittest/util.py at v3.14.10.
# Copyright (c) Python Software Foundation.
# Adapted portions are licensed under the PSF License Agreement.

"""Explicitly runnable unittest subset for CloverVM.

Use Case("test_name").run() or TestSuite([...]).run(result). Discovery,
callable case/suite instances, runners, skip decorators, class/suite
skipping, subtests, class/module cleanups, and
context-manager assertRaises are not supported. Failure/error entries are
(test, exception) pairs, without traceback formatting. successes is a
CloverVM extension.

Skips raised inside a test phase are recorded as (test, reason) pairs.
Legacy results without addSkip receive addSuccess without a warning.

Assertions use minimal messages: failures pass msg unchanged to fail(), even
for invalid container arguments. There are no generated diffs, longMessage or
maxDiff handling. Sequence equality accepts one optional class constraint and
indexes only when matching items could make different sequence types equal.

Subclass and attribute assertions use the existing issubclass/hasattr subset:
stored classes, class tuples and stored attributes, without subclass or
attribute-lookup hooks or descriptor execution. As in issubclass, nonclass
left operands are rejected even with an empty superclass tuple.

Prefix and suffix assertions use the receiver's startswith/endswith methods
and inherit their supported candidate types. On AttributeError or TypeError,
a text/binary family mismatch is reported as an assertion failure. Diagnostic
tuple retries after a negative match, repr calls and attribute reads are omitted.
"""

from builtins import __clover_runtime_type__ as _runtime_type


def _check_tail_types(case, s, candidate, msg):
    if not isinstance(candidate, tuple):
        candidate = (candidate,)
    for tail in candidate:
        if isinstance(tail, str):
            if not isinstance(s, str):
                case.fail(msg)
        elif isinstance(tail, (bytes, bytearray)):
            if not isinstance(s, (bytes, bytearray)):
                case.fail(msg)


def _assert_tail_match(case, s, candidate, method_name, negative, msg):
    try:
        matched = bool(getattr(s, method_name)(candidate))
    except AttributeError:
        _check_tail_types(case, s, candidate, msg)
        raise
    except TypeError:
        _check_tail_types(case, s, candidate, msg)
        raise
    if matched == negative:
        case.fail(msg)


def _count_hashable_elements(sequence):
    counts = {}
    for item in sequence:
        # Update the count through the cell returned by a single dict lookup.
        count = counts.setdefault(item, [0])
        count[0] += 1
    return counts


def _hashable_counts_equal(first_counts, second_counts):
    for counts in (first_counts, second_counts):
        for item in counts:
            if first_counts.get(item) != second_counts.get(item):
                return False
    return True


def _consume_equal_elements(sequence, start, item, consumed):
    count = 0
    for index in range(start, len(sequence)):
        if sequence[index] == item:
            sequence[index] = consumed
            count += 1
    return count


def _unhashable_counts_equal(first, second):
    consumed = object()
    counts_equal = True
    # Finish grouping both lists even after a mismatch. Later comparisons can
    # raise, and those exceptions take precedence over the assertion failure.
    for index in range(len(first)):
        item = first[index]
        if item is consumed:
            continue
        first_count = _consume_equal_elements(first, index, item, consumed)
        second_count = _consume_equal_elements(second, 0, item, consumed)
        if first_count != second_count:
            counts_equal = False
    for index in range(len(second)):
        item = second[index]
        if item is consumed:
            continue
        _consume_equal_elements(second, index, item, consumed)
        counts_equal = False
    return counts_equal


class SkipTest(Exception):
    """Raise this exception to skip a test."""


class TestResult:
    def __init__(self):
        self.testsRun = 0
        self.successes = []
        self.failures = []
        self.errors = []
        self.skipped = []

    def startTest(self, test):
        self.testsRun += 1

    def stopTest(self, test):
        pass

    def addSuccess(self, test):
        self.successes.append(test)

    def addFailure(self, test, error):
        self.failures.append((test, error))

    def addError(self, test, error):
        self.errors.append((test, error))

    def addSkip(self, test, reason):
        self.skipped.append((test, reason))

    def wasSuccessful(self):
        return not self.failures and not self.errors


class _Outcome:
    def __init__(self, result=None):
        self.result = result
        self.success = True

    def runPart(self, case, function, /, *args, **kwargs):
        # An explicit drain inside this phase observes its local success.
        previous_success = self.success
        self.success = True
        try:
            function(*args, **kwargs)
        except KeyboardInterrupt:
            raise
        except SkipTest as error:
            self.success = False
            if self.result is not None:
                reason = str(error)
                add_skip = getattr(self.result, 'addSkip', None)
                if add_skip is None:
                    self.result.addSuccess(case)
                else:
                    add_skip(case, reason)
        except BaseException as error:
            self.success = False
            if self.result is not None:
                case._recordException(self.result, error)
        finally:
            self.success = self.success and previous_success


class TestCase:
    failureException = AssertionError

    def __init__(self, methodName):
        # Validate the explicitly supplied name at construction, like CPython.
        try:
            getattr(self, methodName)
        except AttributeError:
            raise ValueError("no such test method: " + methodName)
        self._testMethodName = methodName
        self._cleanups = []
        self._outcome = None

    def setUp(self):
        pass

    def tearDown(self):
        pass

    def run(self, result=None):
        if result is None:
            result = TestResult()
        result.startTest(self)
        try:
            method = getattr(self, self._testMethodName)
            outcome = _Outcome(result)
            self._outcome = outcome
            try:
                outcome.runPart(self, lambda: self.setUp())
                if outcome.success:
                    outcome.runPart(self, method)
                    outcome.runPart(self, lambda: self.tearDown())
                self.doCleanups()
                if outcome.success:
                    result.addSuccess(self)
                return result
            finally:
                self._outcome = None
        finally:
            result.stopTest(self)

    def addCleanup(self, function, /, *args, **kwargs):
        """Register a callback to run after tearDown or a failed setUp."""
        self._cleanups.append((function, args, kwargs))

    def doCleanups(self):
        """Run pending cleanup callbacks in last-in, first-out order."""
        outcome = self._outcome
        if outcome is None:
            outcome = _Outcome()
        while self._cleanups:
            entry = self._cleanups.pop()
            outcome.runPart(self, entry[0], *entry[1], **entry[2])
        return outcome.success

    def _recordException(self, result, error):
        if isinstance(error, self.failureException):
            result.addFailure(self, error)
        else:
            result.addError(self, error)

    def skipTest(self, reason):
        """Skip this test with the given reason."""
        raise SkipTest(reason)

    def fail(self, msg=None):
        raise self.failureException(msg)

    def assertTrue(self, expr, msg=None):
        if not expr:
            self.fail(msg)

    def assertFalse(self, expr, msg=None):
        if expr:
            self.fail(msg)

    def assertEqual(self, first, second, msg=None):
        if not first == second:
            self.fail(msg)

    def assertNotEqual(self, first, second, msg=None):
        if not first != second:
            self.fail(msg)

    def assertAlmostEqual(self, first, second, places=None, msg=None, delta=None):
        if first == second:
            return
        if delta is not None and places is not None:
            raise TypeError("specify delta or places not both")
        diff = abs(first - second)
        if delta is not None:
            if diff <= delta:
                return
        else:
            if places is None:
                places = 7
            if round(diff, places) == 0:
                return
        self.fail(msg)

    def assertNotAlmostEqual(self, first, second, places=None, msg=None, delta=None):
        if delta is not None and places is not None:
            raise TypeError("specify delta or places not both")
        diff = abs(first - second)
        if not (first == second):
            if delta is not None:
                if diff > delta:
                    return
            else:
                if places is None:
                    places = 7
                if round(diff, places) != 0:
                    return
        self.fail(msg)

    def assertLess(self, a, b, msg=None):
        if not a < b:
            self.fail(msg)

    def assertLessEqual(self, a, b, msg=None):
        if not a <= b:
            self.fail(msg)

    def assertGreater(self, a, b, msg=None):
        if not a > b:
            self.fail(msg)

    def assertGreaterEqual(self, a, b, msg=None):
        if not a >= b:
            self.fail(msg)

    def _assertSequenceEqual(self, seq1, seq2, msg, seq_type,
                             stop_on_type_mismatch):
        # The typed wrappers retain their handling of returning fail overrides.
        if seq_type is not None:
            if not isinstance(seq1, seq_type):
                self.fail(msg)
                if stop_on_type_mismatch:
                    return
            if not isinstance(seq2, seq_type):
                self.fail(msg)
                if stop_on_type_mismatch:
                    return

        try:
            len1 = len(seq1)
            len2 = len(seq2)
        except TypeError:
            self.fail(msg)
            return
        except NotImplementedError:
            self.fail(msg)
            return
        if seq1 == seq2:
            return

        # Only this case can succeed by comparing items. Other item reads
        # would serve only to generate a diagnostic.
        if (seq_type is None and len1 == len2
                and _runtime_type(seq1) is not _runtime_type(seq2)):
            for index in range(len1):
                try:
                    item1 = seq1[index]
                    item2 = seq2[index]
                except TypeError:
                    break
                except IndexError:
                    break
                except NotImplementedError:
                    break
                if item1 != item2:
                    break
            else:
                # An item callback can change an operand's runtime type.
                if _runtime_type(seq1) is not _runtime_type(seq2):
                    return

        self.fail(msg)

    def assertSequenceEqual(self, seq1, seq2, msg=None, seq_type=None):
        """Assert that two ordered sequences compare equal."""
        if seq_type is not None and not isinstance(seq_type, type):
            raise TypeError("seq_type must be a type or None")
        self._assertSequenceEqual(seq1, seq2, msg, seq_type,
                                  stop_on_type_mismatch=True)

    def assertListEqual(self, list1, list2, msg=None):
        self._assertSequenceEqual(list1, list2, msg, list, False)

    def assertTupleEqual(self, tuple1, tuple2, msg=None):
        self._assertSequenceEqual(tuple1, tuple2, msg, tuple, False)

    def assertDictEqual(self, d1, d2, msg=None):
        if not isinstance(d1, dict):
            self.fail(msg)
        if not isinstance(d2, dict):
            self.fail(msg)
        if d1 != d2:
            self.fail(msg)

    def assertCountEqual(self, first, second, msg=None):
        """Assert that two iterables contain each element equally often."""
        first_sequence = list(first)
        second_sequence = list(second)
        try:
            first_counts = _count_hashable_elements(first_sequence)
            second_counts = _count_hashable_elements(second_sequence)
        except TypeError:
            counts_equal = _unhashable_counts_equal(
                first_sequence, second_sequence
            )
        else:
            counts_equal = _hashable_counts_equal(first_counts, second_counts)
        if not counts_equal:
            self.fail(msg)

    def assertIs(self, first, second, msg=None):
        if first is not second:
            self.fail(msg)

    def assertIsNot(self, first, second, msg=None):
        if first is second:
            self.fail(msg)

    def assertIsNone(self, obj, msg=None):
        if obj is not None:
            self.fail(msg)

    def assertIsNotNone(self, obj, msg=None):
        if obj is None:
            self.fail(msg)

    def assertIn(self, member, container, msg=None):
        if member not in container:
            self.fail(msg)

    def assertNotIn(self, member, container, msg=None):
        if member in container:
            self.fail(msg)

    def assertIsInstance(self, obj, cls, msg=None):
        if not isinstance(obj, cls):
            self.fail(msg)

    def assertNotIsInstance(self, obj, cls, msg=None):
        if isinstance(obj, cls):
            self.fail(msg)

    def assertIsSubclass(self, cls, superclass, msg=None):
        try:
            if issubclass(cls, superclass):
                return
        except TypeError:
            if not isinstance(cls, type):
                self.fail(msg)
            raise
        self.fail(msg)

    def assertNotIsSubclass(self, cls, superclass, msg=None):
        try:
            if not issubclass(cls, superclass):
                return
        except TypeError:
            if not isinstance(cls, type):
                self.fail(msg)
            raise
        self.fail(msg)

    def assertHasAttr(self, obj, name, msg=None):
        if not hasattr(obj, name):
            self.fail(msg)

    def assertNotHasAttr(self, obj, name, msg=None):
        if hasattr(obj, name):
            self.fail(msg)

    def assertStartsWith(self, s, prefix, msg=None):
        _assert_tail_match(self, s, prefix, 'startswith', False, msg)

    def assertNotStartsWith(self, s, prefix, msg=None):
        _assert_tail_match(self, s, prefix, 'startswith', True, msg)

    def assertEndsWith(self, s, suffix, msg=None):
        _assert_tail_match(self, s, suffix, 'endswith', False, msg)

    def assertNotEndsWith(self, s, suffix, msg=None):
        _assert_tail_match(self, s, suffix, 'endswith', True, msg)

    def assertRaises(self, expected_exception, *args, **kwargs):
        # Validate before calling the function, including the no-exception path.
        if isinstance(expected_exception, tuple):
            for exception in expected_exception:
                if not issubclass(exception, BaseException):
                    raise TypeError("expected an exception class")
        elif not issubclass(expected_exception, BaseException):
            raise TypeError("expected an exception class")
        if not args:
            raise TypeError("assertRaises requires a callable")
        # Extract the callable without reserving any of its keyword names.
        function = args[0]
        args = args[1:]
        try:
            function(*args, **kwargs)
        except BaseException as error:
            if isinstance(error, expected_exception):
                return None
            raise
        self.fail("expected exception was not raised")


class TestSuite:
    def __init__(self, tests=()):
        self._tests = []
        self.addTests(tests)

    def addTest(self, test):
        self._tests.append(test)

    def addTests(self, tests):
        for test in tests:
            self.addTest(test)

    def run(self, result):
        for test in self._tests:
            test.run(result)
        return result
