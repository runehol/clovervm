"""Compare sequences and generate unified and context text diffs."""

# Matching and diff algorithms adapted from CPython's Lib/difflib.py at v3.14.10.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

from builtins import __clover_runtime_type__ as _runtime_type
from heapq import nlargest as _nlargest

__all__ = ('Match', 'SequenceMatcher', 'get_close_matches', 'unified_diff',
           'context_diff')

class Match(tuple):
    """The start in each sequence and the length of a matching block."""

    def __new__(cls, a, b, size):
        return tuple.__new__(cls, (a, b, size))

    @property
    def a(self):
        return tuple.__getitem__(self, 0)

    @property
    def b(self):
        return tuple.__getitem__(self, 1)

    @property
    def size(self):
        return tuple.__getitem__(self, 2)

    def __repr__(self):
        return (self.__class__.__name__ + '(a=' + repr(tuple.__getitem__(self, 0)) +
                ', b=' + repr(tuple.__getitem__(self, 1)) +
                ', size=' + repr(tuple.__getitem__(self, 2)) + ')')

    def __str__(self):
        return repr(self)


def _ratio(matches, length):
    return 2.0 * matches / length if length else 1.0


class SequenceMatcher:
    """Find matching blocks in two sequences of hashable elements."""

    def __init__(self, isjunk=None, a='', b='', autojunk=True):
        self.isjunk = isjunk
        self.autojunk = autojunk
        self.a = None
        self.b = None
        self.set_seqs(a, b)

    def set_seqs(self, a, b):
        """Set both sequences."""
        self.set_seq1(a)
        self.set_seq2(b)

    def set_seq1(self, a):
        """Replace the first sequence and retain the index of the second."""
        if a is self.a:
            return
        self.a = a
        self.matching_blocks = None
        self.opcodes = None

    def set_seq2(self, b):
        """Replace the second sequence and rebuild its index."""
        if b is self.b:
            return
        self.b = b
        self.matching_blocks = None
        self.opcodes = None
        self.fullbcount = None
        self._index_second_sequence()

    def _index_second_sequence(self):
        b = self.b
        b2j = {}
        self.b2j = b2j
        for entry in enumerate(b):
            b2j.setdefault(entry[1], []).append(entry[0])

        junk = {}
        self._bjunk = junk
        isjunk = self.isjunk
        if isjunk:
            for element in b2j:
                if isjunk(element):
                    junk[element] = None
            for element in junk:
                del b2j[element]

        length = len(b)
        if self.autojunk and length >= 200:
            threshold = length // 100 + 1
            popular = {}
            for entry in b2j.items():
                if len(entry[1]) > threshold:
                    popular[entry[0]] = None
            for element in popular:
                del b2j[element]

    def find_longest_match(self, alo=0, ahi=None, blo=0, bhi=None):
        """Find the longest match within the supplied half-open bounds."""
        a = self.a
        b = self.b
        b2j = self.b2j
        is_junk = self._bjunk.__contains__
        if ahi is None:
            ahi = len(a)
        if bhi is None:
            bhi = len(b)

        best_i = alo
        best_j = blo
        best_size = 0
        lengths = {}
        # Each row tracks contiguous runs ending at a position in b.
        # Ascending indices and strict improvement preserve ties.
        for i in range(alo, ahi):
            next_lengths = {}
            for j in b2j.get(a[i], ()):
                if j < blo:
                    continue
                if j >= bhi:
                    break
                size = lengths.get(j - 1, 0) + 1
                next_lengths[j] = size
                if size > best_size:
                    best_i = i - size + 1
                    best_j = j - size + 1
                    best_size = size
            lengths = next_lengths

        # Popular elements can extend an anchor. Explicit junk can extend
        # the result only after the non-junk extension.
        for extend_junk in (False, True):
            while (best_i > alo and best_j > blo and
                   is_junk(b[best_j - 1]) == extend_junk and
                   a[best_i - 1] == b[best_j - 1]):
                best_i -= 1
                best_j -= 1
                best_size += 1
            while (best_i + best_size < ahi and best_j + best_size < bhi and
                   is_junk(b[best_j + best_size]) == extend_junk and
                   a[best_i + best_size] == b[best_j + best_size]):
                best_size += 1

        return Match(best_i, best_j, best_size)

    def get_matching_blocks(self):
        """Return ordered, non-adjacent blocks followed by a zero-size block."""
        if self.matching_blocks is not None:
            return self.matching_blocks
        len_a = len(self.a)
        len_b = len(self.b)
        pending = [(0, len_a, 0, len_b)]
        blocks = []
        while pending:
            bounds = pending.pop()
            block = self.find_longest_match(bounds[0], bounds[1], bounds[2], bounds[3])
            i = block[0]
            j = block[1]
            size = block[2]
            if size:
                blocks.append(block)
                if bounds[0] < i and bounds[2] < j:
                    pending.append((bounds[0], i, bounds[2], j))
                if i + size < bounds[1] and j + size < bounds[3]:
                    pending.append((i + size, bounds[1], j + size, bounds[3]))
        blocks.sort()

        merged = []
        start_a = 0
        start_b = 0
        length = 0
        for block in blocks:
            i = block[0]
            j = block[1]
            size = block[2]
            if start_a + length == i and start_b + length == j:
                length += size
            else:
                if length:
                    merged.append(Match(start_a, start_b, length))
                start_a = i
                start_b = j
                length = size
        if length:
            merged.append(Match(start_a, start_b, length))
        merged.append(Match(len_a, len_b, 0))
        self.matching_blocks = merged
        return merged

    def get_opcodes(self):
        """Return the operations that transform the first sequence into the second."""
        if self.opcodes is not None:
            return self.opcodes

        answer = []
        self.opcodes = answer
        i = 0
        j = 0
        for block in self.get_matching_blocks():
            ai = block[0]
            bj = block[1]
            size = block[2]
            if i < ai and j < bj:
                answer.append(('replace', i, ai, j, bj))
            elif i < ai:
                answer.append(('delete', i, ai, j, bj))
            elif j < bj:
                answer.append(('insert', i, ai, j, bj))
            i = ai + size
            j = bj + size
            if size:
                answer.append(('equal', ai, i, bj, j))
        return answer

    def get_grouped_opcodes(self, n=3):
        """Iterate over clusters of changes with up to n lines of context."""
        return _GroupedOpcodes(self, n)

    def ratio(self):
        """Return the similarity computed from matching blocks."""
        matches = 0
        for block in self.get_matching_blocks():
            matches += block[2]
        return _ratio(matches, len(self.a) + len(self.b))

    def quick_ratio(self):
        """Return an upper bound using element counts without regard to order."""
        if self.fullbcount is None:
            counts = {}
            self.fullbcount = counts
            for element in self.b:
                counts[element] = counts.get(element, 0) + 1
        counts = self.fullbcount
        available = {}
        matches = 0
        for element in self.a:
            if element in available:
                count = available[element]
            else:
                count = counts.get(element, 0)
            available[element] = count - 1
            if count > 0:
                matches += 1
        return _ratio(matches, len(self.a) + len(self.b))

    def real_quick_ratio(self):
        """Return an upper bound using only the input lengths."""
        len_a = len(self.a)
        len_b = len(self.b)
        return _ratio(min(len_a, len_b), len_a + len_b)


def get_close_matches(word, possibilities, n=3, cutoff=0.6):
    """Return up to n candidates with a score of at least cutoff."""
    if not n > 0:
        raise ValueError('n must be > 0: ' + repr(n))
    if not 0.0 <= cutoff <= 1.0:
        raise ValueError('cutoff must be in [0.0, 1.0]: ' + repr(cutoff))

    matcher = SequenceMatcher()
    matcher.set_seq2(word)
    scored = []
    for candidate in possibilities:
        matcher.set_seq1(candidate)
        if (matcher.real_quick_ratio() >= cutoff and
                matcher.quick_ratio() >= cutoff and matcher.ratio() >= cutoff):
            scored.append((matcher.ratio(), candidate))
    matches = []
    for entry in _nlargest(n, scored):
        matches.append(entry[1])
    return matches


_END = object()


class _DiffIterator:
    """Share advancement and failure handling for lazy diff streams."""

    def __init__(self):
        self._running = False
        self._done = False

    def __iter__(self):
        return self

    def __next__(self):
        if self._done:
            raise StopIteration
        if self._running:
            raise ValueError('generator already executing')

        self._running = True
        try:
            result = self._advance()
        except StopIteration:
            self._done = True
            raise RuntimeError('generator raised StopIteration')
        except BaseException:
            self._done = True
            raise
        else:
            self._done = result is _END
        finally:
            if self._done:
                self._release()
            self._running = False

        if self._done:
            raise StopIteration
        return result


class _GroupedOpcodes(_DiffIterator):
    def __init__(self, matcher, n):
        _DiffIterator.__init__(self)
        self._matcher = matcher
        self._n = n
        self._codes = None
        self._split = None

    def _start(self):
        n = self._n
        codes = self._matcher.get_opcodes()
        if not codes:
            codes = [('equal', 0, 1, 0, 1)]
        # The reference trims the cached first and last opcodes in place.
        first = codes[0]
        if first[0] == 'equal':
            codes[0] = ('equal', max(first[1], first[2] - n), first[2],
                        max(first[3], first[4] - n), first[4])
        last = codes[-1]
        if last[0] == 'equal':
            codes[-1] = ('equal', last[1], min(last[2], last[1] + n),
                         last[3], min(last[4], last[3] + n))
        self._max_gap = n + n
        self._codes = iter(codes)

    def _advance(self):
        if self._codes is None:
            self._start()
        if self._codes is _END:
            return _END

        n = self._n
        group = []
        split = self._split
        if split is not None:
            group.append(('equal', max(split[1], split[2] - n), split[2],
                          max(split[3], split[4] - n), split[4]))
            self._split = None

        while True:
            code = next(self._codes, _END)
            if code is _END:
                self._codes = _END
                break
            if code[0] == 'equal' and code[2] - code[1] > self._max_gap:
                group.append(('equal', code[1], min(code[2], code[1] + n),
                              code[3], min(code[4], code[3] + n)))
                self._split = code
                return group
            group.append(code)

        if group and (len(group) != 1 or group[0][0] != 'equal'):
            return group
        return _END

    def _release(self):
        self._matcher = None
        self._n = None
        self._max_gap = None
        self._codes = None
        self._split = None


def _format_unified_range(start, stop):
    length = stop - start
    if length == 1:
        return str(start + 1)
    if length == 0:
        return str(start) + ',0'
    return str(start + 1) + ',' + str(length)


def _check_text_inputs(a, b, metadata):
    for sequence in (a, b):
        if sequence and not isinstance(sequence[0], str):
            name = _runtime_type(sequence[0]).__name__
            raise TypeError('lines to compare must be str, not ' + name +
                            ' (' + repr(sequence[0]) + ')')
    for sequence in (a, b):
        if isinstance(sequence, str):
            raise TypeError('input must be a sequence of strings, not ' +
                            _runtime_type(sequence).__name__)
    for value in metadata:
        if not isinstance(value, str):
            raise TypeError('all arguments must be str, not: ' + repr(value))


class _UnifiedDiff(_DiffIterator):
    def __init__(self, a, b, fromfile, tofile, fromfiledate, tofiledate, n, lineterm):
        _DiffIterator.__init__(self)
        self._a = a
        self._b = b
        self._metadata = (fromfile, tofile, fromfiledate, tofiledate, lineterm)
        self._n = n
        self._groups = None
        self._group = None
        self._opcodes = None
        self._lines = None
        self._addition = None
        self._to_header_pending = False

    def _advance(self):
        lineterm = self._metadata[4]
        if self._groups is None:
            _check_text_inputs(self._a, self._b, self._metadata)
            matcher = SequenceMatcher(None, self._a, self._b)
            self._groups = matcher.get_grouped_opcodes(self._n)
            self._group = next(self._groups, _END)
            if self._group is _END:
                return _END
            fromdate = self._metadata[2]
            todate = self._metadata[3]
            fromdate = '\t' + str(fromdate) if fromdate else ''
            self._todate = '\t' + str(todate) if todate else ''
            self._to_header_pending = True
            return '--- ' + str(self._metadata[0]) + fromdate + str(lineterm)

        if self._to_header_pending:
            self._to_header_pending = False
            return '+++ ' + str(self._metadata[1]) + self._todate + str(lineterm)

        while True:
            if self._lines is not None:
                line = next(self._lines, _END)
                if line is not _END:
                    return self._prefix + line
                self._lines = None

            if self._addition is not None:
                code = self._addition
                self._addition = None
                self._prefix = '+'
                self._lines = iter(self._b[code[3]:code[4]])
                continue

            if self._opcodes is None:
                group = self._group
                first = group[0]
                last = group[-1]
                old_range = _format_unified_range(first[1], last[2])
                new_range = _format_unified_range(first[3], last[4])
                self._opcodes = iter(group)
                return '@@ -' + old_range + ' +' + new_range + ' @@' + str(lineterm)

            code = next(self._opcodes, _END)
            if code is _END:
                self._group = next(self._groups, _END)
                if self._group is _END:
                    return _END
                self._opcodes = None
                continue

            tag = code[0]
            if tag == 'equal':
                self._prefix = ' '
                self._lines = iter(self._a[code[1]:code[2]])
            elif tag == 'replace' or tag == 'delete':
                if tag == 'replace':
                    self._addition = code
                self._prefix = '-'
                self._lines = iter(self._a[code[1]:code[2]])
            else:
                self._prefix = '+'
                self._lines = iter(self._b[code[3]:code[4]])

    def _release(self):
        self._a = None
        self._b = None
        self._metadata = None
        self._n = None
        self._groups = None
        self._group = None
        self._opcodes = None
        self._lines = None
        self._addition = None
        self._todate = None


def unified_diff(a, b, fromfile='', tofile='', fromfiledate='', tofiledate='',
                 n=3, lineterm='\n'):
    """Iterate over the control and body lines of a unified text diff."""
    return _UnifiedDiff(a, b, fromfile, tofile, fromfiledate, tofiledate, n, lineterm)


def _format_context_range(start, stop):
    beginning = start + 1
    length = stop - start
    if not length:
        beginning -= 1
    if length <= 1:
        return str(beginning)
    return str(beginning) + ',' + str(beginning + length - 1)


_CONTEXT_PREFIX = {'equal': '  ', 'replace': '! ', 'delete': '- ', 'insert': '+ '}


class _ContextDiff(_DiffIterator):
    def __init__(self, a, b, fromfile, tofile, fromfiledate, tofiledate, n, lineterm):
        _DiffIterator.__init__(self)
        self._a = a
        self._b = b
        self._metadata = (fromfile, tofile, fromfiledate, tofiledate, lineterm)
        self._n = n
        self._groups = None
        self._group = None
        self._phase = 'tofile'
        self._opcodes = None
        self._lines = None

    def _next_body_line(self, sequence, offset, skip_tag):
        if self._opcodes is None:
            # An unchanged side has a range header but no body, even context.
            for code in self._group:
                tag = code[0]
                if tag != 'equal' and tag != skip_tag:
                    self._opcodes = iter(self._group)
                    break
            else:
                return _END

        while True:
            if self._lines is not None:
                line = next(self._lines, _END)
                if line is not _END:
                    return self._prefix + line
                self._lines = None

            code = next(self._opcodes, _END)
            if code is _END:
                self._opcodes = None
                return _END
            tag = code[0]
            if tag != skip_tag:
                self._prefix = _CONTEXT_PREFIX[tag]
                self._lines = iter(sequence[code[offset]:code[offset + 1]])

    def _advance(self):
        lineterm = self._metadata[4]
        if self._groups is None:
            _check_text_inputs(self._a, self._b, self._metadata)
            matcher = SequenceMatcher(None, self._a, self._b)
            self._groups = matcher.get_grouped_opcodes(self._n)
            self._group = next(self._groups, _END)
            if self._group is _END:
                return _END
            fromdate = self._metadata[2]
            todate = self._metadata[3]
            fromdate = '\t' + str(fromdate) if fromdate else ''
            self._todate = '\t' + str(todate) if todate else ''
            return '*** ' + str(self._metadata[0]) + fromdate + str(lineterm)

        if self._phase == 'tofile':
            self._phase = 'separator'
            return '--- ' + str(self._metadata[1]) + self._todate + str(lineterm)

        while True:
            group = self._group
            if self._phase == 'separator':
                self._phase = 'old_range'
                return '***************' + lineterm
            if self._phase == 'old_range':
                self._phase = 'old_body'
                old_range = _format_context_range(group[0][1], group[-1][2])
                return '*** ' + old_range + ' ****' + str(lineterm)
            if self._phase == 'old_body':
                line = self._next_body_line(self._a, 1, 'insert')
                if line is not _END:
                    return line
                self._phase = 'new_body'
                new_range = _format_context_range(group[0][3], group[-1][4])
                return '--- ' + new_range + ' ----' + str(lineterm)

            line = self._next_body_line(self._b, 3, 'delete')
            if line is not _END:
                return line
            self._group = next(self._groups, _END)
            if self._group is _END:
                return _END
            self._phase = 'separator'

    def _release(self):
        self._a = None
        self._b = None
        self._metadata = None
        self._n = None
        self._groups = None
        self._group = None
        self._opcodes = None
        self._lines = None
        self._todate = None


def context_diff(a, b, fromfile='', tofile='', fromfiledate='', tofiledate='',
                 n=3, lineterm='\n'):
    """Iterate over the control and body lines of a context text diff."""
    return _ContextDiff(a, b, fromfile, tofile, fromfiledate, tofiledate, n, lineterm)
