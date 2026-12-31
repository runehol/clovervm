# Stream fixtures generated with CPython 3.14.10. The first ten raw words
# are also the mt19937ar authors' init_by_array example.
# The 16-byte randbytes fixture follows CPython's Lib/test/test_random.py.
# That fixture is copyright (c) Python Software Foundation and licensed under
# the PSF License Agreement.

import random as random_module
from math import copysign, inf, isclose, isnan, nan
from random import Random


def raises(error, function, *args, **kwargs):
    try:
        function(*args, **kwargs)
    except error:
        return
    raise AssertionError("expected an exception")


key = 291 | (564 << 32) | (837 << 64) | (1110 << 96)
r = Random(key)
for word in (1067595299, 955945823, 477289528, 4107218783, 4228976476,
             3344332714, 3355579695, 227628506, 810200273, 2591290167):
    assert r.getrandbits(32) == word

# CPython 3.14.10 checkpoints for a 626-word seed. Draws 226/227
# straddle the wrapped recurrence, and 623/624 straddle the next twist.
r = Random((1 << 20031) + (1 << 19936) + (1 << 47) + 9)
checkpoints = {
    0: 2394070786,
    226: 2173056896,
    227: 660317792,
    396: 2100509598,
    397: 117152961,
    623: 1656310699,
    624: 2884961517,
    625: 3262898796,
}
for index in range(626):
    draw = r.getrandbits(32)
    expected = checkpoints.get(index)
    if expected is not None:
        assert draw == expected

seed = (1 << 100) + 17
r = Random(x=-seed)
assert r.getstate() == Random(seed).getstate()
assert r.getstate()[1][-1] == 624
assert r.getrandbits(0) == 0
assert r.getstate()[1][-1] == 624
assert r.random() == 0.44461458777686025
assert r.getrandbits(33) == 4596609720
assert r.randrange(start=40, stop=-80, step=-3) == -65
assert r.getrandbits(100) == 1169123685144677328515553730988
assert r.randrange(1 << 120) == 25243094780202072874255386820617387
assert r.getrandbits(64) == 5319768650984189603
assert r.getrandbits(65) == 2146790532285828582
assert r.getstate()[1][-1] == 22
assert Random(False).getstate() == Random(0).getstate()
assert Random(True).getstate() == Random(1).getstate()

before = r.getstate()
try:
    Random.random(self=r)
except TypeError:
    pass
else:
    raise AssertionError("random() accepted self by keyword")
assert r.getstate() == before


class Payload(int):
    def __int__(self):
        raise AssertionError("seed payload was converted")

    def __abs__(self):
        raise AssertionError("seed payload was converted")

    def __index__(self):
        raise AssertionError("integer payload was converted")


r.seed(a=Payload(-seed), version=1)
assert r.getstate() == Random(seed).getstate()
assert r.getrandbits(Payload(33)) == Random(seed).getrandbits(33)
assert r.randrange(Payload(2), Payload(3), Payload(1)) == 2

r = Random(17)
for i in range(623):
    r.getrandbits(32)
marker = object()
snapshot = (3, r.getstate()[1], marker)
assert snapshot[1][-1] == 623
a = r.random()
b = r.getrandbits(1025)
restored = Random(0)
restored.setstate(state=snapshot)
assert restored.getstate()[2] is marker
assert restored.random() == a
assert restored.getrandbits(1025) == b
assert restored.getstate()[1] == r.getstate()[1]

legacy = []
for word in snapshot[1]:
    if word >= 1 << 31:
        word -= 1 << 32
    legacy.append(word)
restored.setstate((2, tuple(legacy), marker))
assert restored.getstate() == snapshot
restored.seed(17)
assert restored.getstate()[2] is None

restored.setstate(snapshot)
before = restored.getstate()
words = snapshot[1]
raises(ValueError, restored.setstate, (1, words, None))
raises(ValueError, restored.setstate, (3, words[:-1] + (625,), None))
raises(ValueError, restored.setstate, (2, words[:-1] + (-1,), None))
raises(ValueError, restored.setstate, (3, (0,), None))
raises(OverflowError, restored.setstate, (3, (1 << 32,) + words[1:], None))
raises(OverflowError, restored.setstate, (3, (-1,) + words[1:], None))
raises(TypeError, restored.setstate, (3, ("word",) + words[1:], None))
raises(TypeError, restored.setstate, (3, list(words), None))
raises(TypeError, restored.seed, "seed")
raises(ValueError, restored.getrandbits, -(1 << 100))
raises(OverflowError, restored.getrandbits, 1 << 64)
raises(TypeError, restored.getrandbits, 2.0)
raises(TypeError, restored.getrandbits, k=2)
raises(TypeError, restored.randrange, 7, None, True)
raises(TypeError, restored.randrange, 0, 0, 0.0)
raises(ValueError, restored.randrange, 0, 0, 0)
raises(ValueError, restored.randrange, 0, 4, -1)
assert restored.getstate() == before


class Draws(Random):
    def seed(self, a=None, version=2):
        self.initial_seed = a
        self.widths = []
        Random.seed(self, a, version)

    def getrandbits(self, k, /):
        self.widths.append(k)
        if len(self.widths) == 1:
            Random.seed(self, 1)
            return 7
        return Random.getrandbits(self, k)


override = Draws(3)
assert override.initial_seed == 3
expected = Random(1)
assert override.randrange(5) == expected.randrange(5)
assert override.widths == [3, 3]
assert override.getstate() == expected.getstate()


class EntropyReader:
    def __init__(self, path, mode):
        assert path == "/dev/urandom"
        assert mode == "rb"
        self.reads = 0

    def __enter__(self):
        return self

    def __exit__(self, kind, error, traceback):
        closed.append(True)

    def read(self, size):
        self.reads += 1
        if self.reads == 1:
            assert size == 2496
            return b"\x01\x00\x00\x00"
        assert size == 2492
        if fail:
            return b""
        return bytes(2492)


closed = []
original = random_module._FileIO
try:
    random_module._FileIO = EntropyReader
    fail = False
    automatic = Random()
    # The entropy key is [1, 0, ...], with all trailing zero words included.
    assert automatic.getrandbits(32) == 2109933210
    assert closed == [True]
    fail = True
    before = automatic.getstate()
    raises(OSError, automatic.seed, None)
    assert automatic.getstate() == before
    assert closed == [True, True]

    # Cached imports, explicit seeds, restores, and draws need no entropy.
    import random as cached_module
    assert cached_module is random_module
    assert random_module.getstate()[1][-1] == 624
    cached_module.seed(17)
    before = cached_module.getstate()
    cached_module.setstate(before)
    assert cached_module.getrandbits(32) == Random(17).getrandbits(32)
    assert closed == [True, True]
    before = cached_module.getstate()
    raises(OSError, cached_module.seed, None)
    assert cached_module.getstate() == before
    assert closed == [True, True, True]

    fail = False
    cached_module.seed()
    automatic.seed()
    assert cached_module.getstate() == automatic.getstate()
    assert closed == [True, True, True, True, True]
finally:
    random_module._FileIO = original


# Sequence and inclusive integer draws, with fixtures from CPython 3.14.10.
def check_sequence_and_integer_draws():
    r = Random(17)
    reference = Random(17)
    assert r.choice(seq="abcdef") == "e"
    reference.getrandbits(32)
    assert r.getstate() == reference.getstate()

    items = [0, 1, 2, 3, 4, 5]
    alias = items
    assert r.shuffle(x=items) is None
    assert alias == [5, 0, 1, 4, 2, 3]
    for i in range(7):
        reference.getrandbits(32)
    assert r.getstate() == reference.getstate()

    assert r.randint(a=-(1 << 70), b=1 << 70) == 141327572527171081967
    for i in range(6):
        reference.getrandbits(32)
    assert r.getstate() == reference.getstate()
    assert r.getrandbits(32) == 473142372

    marker = object()
    for sequence in ([marker], (marker,), {0: marker}):
        assert r.choice(sequence) is marker
    assert Random(17).choice(b"abc") == 99
    binary = bytearray(b"abc")
    binary_draws = Random(17)
    assert binary_draws.choice(binary) == 99
    assert binary_draws.shuffle(binary) is None
    assert binary == bytearray(b"acb")

    before = r.getstate()
    raises(IndexError, r.choice, [])
    raises(TypeError, r.choice, 3)
    raises(TypeError, r.choice, population=[marker])
    raises(TypeError, r.shuffle, 3)
    raises(TypeError, r.shuffle, [], None)
    raises(TypeError, r.randint, 1)
    raises(TypeError, r.randint, 1.0, 2)
    raises(TypeError, r.randint, 5, 2.0)
    raises(ValueError, r.randint, 5, 2)
    assert r.shuffle([]) is None
    assert r.shuffle((marker,)) is None
    assert r.getstate() == before

    r = Random(17)
    reference = Random(17)
    raises(KeyError, r.choice, {1: marker})
    for i in range(2):
        reference.getrandbits(32)
    assert r.getstate() == reference.getstate()
    raises(TypeError, r.shuffle, (1, 2))
    for i in range(2):
        reference.getrandbits(32)
    assert r.getstate() == reference.getstate()
    assert r.randint(Payload(2), Payload(2)) == 2
    for i in range(2):
        reference.getrandbits(32)
    assert r.getstate() == reference.getstate()
    assert r.randint(False, False) == 0
    reference.getrandbits(32)
    assert r.getstate() == reference.getstate()


check_sequence_and_integer_draws()


def check_inverted_bigint_bounds():
    r = Random(17)
    before = r.getstate()
    try:
        r.randint(1 << 15000, 0)
    except ValueError as error:
        # The diagnostic omits the bounds to avoid decimal conversion.
        assert str(error) == "empty range for randint()"
    else:
        raise AssertionError("randint accepted inverted bounds")
    assert r.getstate() == before


check_inverted_bigint_bounds()


class SequenceDraws(Random):
    def _randbelow(self, width):
        events.append(("draw", width))
        return 0

    def randrange(self, *args):
        raise AssertionError("randint routed through randrange")


def replacement(width):
    raise AssertionError("in-progress draw reloaded _randbelow")


failure = RuntimeError("sequence callback")


class CallbackSequence:
    def __init__(self, fail_on):
        self.data = [10, 20, 30]
        self.length_calls = 0
        self.fail_on = fail_on

    def __bool__(self):
        raise AssertionError("choice tested sequence truth")

    def __len__(self):
        events.append("len")
        self.length_calls += 1
        if self.fail_on == "len" and self.length_calls == 2:
            raise failure
        if self.fail_on == "set" or self.length_calls == 2:
            r._randbelow = replacement
            return 3
        return 2

    def __getitem__(self, index):
        events.append(("get", index))
        return self.data[index]

    def __setitem__(self, index, value):
        events.append(("set", index, value))
        if self.fail_on == "set" and index == 0:
            raise failure
        self.data[index] = value


events = []
r = SequenceDraws(17)
assert r.choice(CallbackSequence(None)) == 10
assert events == ["len", "len", ("draw", 3), ("get", 0)]

events = []
r = SequenceDraws(17)
try:
    r.choice(CallbackSequence("len"))
except RuntimeError as error:
    assert error is failure
else:
    raise AssertionError("choice ignored the second length failure")
assert events == ["len", "len"]

events = []
r = SequenceDraws(17)
sequence = CallbackSequence("set")
try:
    r.shuffle(sequence)
except RuntimeError as error:
    assert error is failure
else:
    raise AssertionError("shuffle ignored the second store failure")
assert events == ["len", ("draw", 3), ("get", 0), ("get", 2),
                  ("set", 2, 10), ("set", 0, 30)]
assert sequence.data == [10, 20, 10]

events = []
r = SequenceDraws(17)
assert r.randint(a=-2, b=3) == -2
assert events == [("draw", 6)]


def check_sampling_streams():
    # The CPython 3.14.10 cutoff for k=5 is 21. The sparse draw retries 9.
    r = Random(17)
    assert r.sample(population=list(range(21)), k=5) == [16, 13, 9, 11, 18]
    reference = Random(17)
    for _ in range(7):
        reference.getrandbits(32)
    assert r.getstate() == reference.getstate()
    assert r.getrandbits(32) == 750280511

    r.seed(17)
    assert r.sample(tuple(range(22)), 5) == [16, 13, 9, 11, 5]
    reference.getrandbits(32)
    assert r.getstate() == reference.getstate()
    assert r.getrandbits(32) == 3290406397

    r.seed(17)
    population = [[], {}, []]
    selections = r.sample(population, len(population))
    assert selections[0] is population[2]
    assert selections[1] is population[1]
    assert selections[2] is population[0]
    assert Random(17).sample("abc", True) == ["c"]
    assert Random(17).sample(b"abc", 1) == [99]
    assert Random(17).sample(bytearray(b"abc"), 1) == [99]

    for counts in ([0, 2, 3], [0, 20, 25]):
        expanded = []
        for i in range(3):
            for _ in range(counts[i]):
                expanded.append(population[i])
        r.seed(17)
        reference.seed(17)
        actual = r.sample(population, 5, counts=iter(counts))
        expected = reference.sample(expanded, 5)
        for i in range(5):
            assert actual[i] is expected[i]
        assert r.getstate() == reference.getstate()

    r.seed(17)
    assert r.sample("abc", 5, counts=[10, -4, 10]) == ["c", "c", "a", "a", "c"]
    assert r.getstate()[1][-1] == 7
    r.seed(17)
    assert r.sample("ab", 4, counts=[1 << 60, 1 << 60]) == ["b", "b", "b", "a"]
    assert r.getstate()[1][-1] == 8
    assert r.getrandbits(32) == 3290406397


def check_sampling_validation():
    r = Random(17)
    before = r.getstate()
    raises(TypeError, r.sample, {0: "a"}, 0)
    raises(TypeError, r.sample, [1], 1, [1])
    raises(TypeError, r.sample, [1], 1.0)
    raises(ValueError, r.sample, [1], 2.0)
    raises(ValueError, r.sample, [1], "invalid k", counts=[])
    raises(TypeError, r.sample, [1], -1, counts=[1.0])
    raises(ValueError, r.sample, [1], "invalid k", counts=[-1])
    raises(OverflowError, r.sample, [1], -1, counts=[1 << 63])
    assert r.sample([], 0, counts=[]) == []
    assert r.sample([1], 0, counts=[0]) == []
    assert r.getstate() == before


class SamplingTrace(list):
    def __len__(self):
        events.append("len")
        return list.__len__(self)

    def __iter__(self):
        events.append("iter")
        return list.__iter__(self)

    def __getitem__(self, i):
        events.append(("get", i))
        return list.__getitem__(self, i)


class TracedSampler(Random):
    def _randbelow(self, n):
        draw = Random._randbelow(self, n)
        events.append(("draw", n, draw))
        return draw

    def random(self):
        events.append("random")
        return Random.random(self)


def check_sampling_access():
    r = TracedSampler(17)
    events.clear()
    assert r.sample(SamplingTrace(list(range(21))), 0) == []
    # The managed list constructor uses __iter__ without a length hint.
    assert events == ["len", "iter"]

    events.clear()
    assert r.sample(SamplingTrace(list(range(22))), 5) == [16, 13, 9, 11, 5]
    assert events == ["len", ("draw", 22, 16), ("get", 16),
                      ("draw", 22, 13), ("get", 13),
                      ("draw", 22, 9), ("get", 9),
                      ("draw", 22, 11), ("get", 11),
                      ("draw", 22, 9), ("draw", 22, 5), ("get", 5)]

    # For k=6 the threshold grows to 21 + 4**3.
    for n in (85, 86):
        events.clear()
        r.seed(17)
        assert r.sample(SamplingTrace(list(range(n))), 6) == [66, 53, 38, 46, 37, 22]
        if n == 85:
            assert events[:3] == ["len", "iter", ("draw", 85, 66)]
        else:
            assert events[:3] == ["len", ("draw", 86, 66), ("get", 66)]

    events.clear()
    r.seed(17)
    assert r.sample(SamplingTrace(["a", "b", "c"]), 5, counts=[0, 20, 25]) == [
        "c", "c", "b", "c", "b"]
    assert events == ["len", ("draw", 45, 33), ("draw", 45, 26),
                      ("draw", 45, 19), ("draw", 45, 23), ("draw", 45, 18),
                      ("get", 2), ("get", 2), ("get", 1), ("get", 2), ("get", 1)]


def check_choices_streams_and_validation():
    r = Random(17)
    reference = Random(17)
    assert r.choices(population="abc", k=5) == ["b", "c", "c", "a", "c"]
    for _ in range(5):
        reference.random()
    assert r.getstate() == reference.getstate()
    assert r.getrandbits(32) == 3024601294

    r.seed(17)
    assert r.choices("abc", iter([1, 0.5, 3]), k=5) == ["c", "c", "c", "b", "c"]
    assert r.getstate() == reference.getstate()
    r.seed(17)
    assert r.choices("abc", cum_weights=(1, 1.5, 4.5), k=5) == ["c", "c", "c", "b", "c"]
    assert r.getstate() == reference.getstate()
    assert Random(17).choices("ab", [False, True], k=True) == ["b"]

    before = r.getstate()
    raises(TypeError, r.choices, "ab", [1, 1], None)
    raises(TypeError, r.choices, "ab", [1, 1], cum_weights=[1, 2], k=0)
    raises(TypeError, r.choices, "ab", 1)
    raises(ValueError, r.choices, "ab", [1], k=-1)
    raises(ValueError, r.choices, "ab", [0, 0], k=2.0)
    raises(ValueError, r.choices, "ab", cum_weights=[1, -1], k=0)
    raises(ValueError, r.choices, "a", [float("inf")])
    raises(ValueError, r.choices, "a", [float("nan")])
    raises(OverflowError, r.choices, "a", [1 << 1100])
    raises(IndexError, r.choices, [], [], k=0)
    raises(TypeError, r.choices, "ab", [1, 1], k=2.0)
    raises(OverflowError, r.choices, "ab", k=1 << 63)
    assert r.choices([], k=0) == []
    assert r.choices("ab", [1, 1], k=-1) == []
    assert r.getstate() == before


def check_choices_access():
    r = TracedSampler(17)
    events.clear()
    raises(IndexError, r.choices, SamplingTrace(), k=1)
    assert events == ["len", "random", ("get", 0)]
    assert r.getstate()[1][-1] == 2
    assert r.getrandbits(32) == 3464710496

    r.seed(17)
    events.clear()
    assert r.choices(SamplingTrace(["a", "b", "c"]),
                     cum_weights=SamplingTrace([1, 1.5, 4.5]), k=2) == ["c", "c"]
    assert events == ["len", "len", ("get", -1),
                      "random", ("get", 1), ("get", 2),
                      "random", ("get", 1), ("get", 2)]

    # The largest binary64 draw below 1 rounds back to the subnormal total.
    r.random = lambda: 0.9999999999999999
    assert r.choices("ab", [1e-323, 1e-323]) == ["b"]


check_sampling_streams()
check_sampling_validation()
check_sampling_access()
check_choices_streams_and_validation()
check_choices_access()


def check_continuous_draws():
    r = Random(17)
    reference = Random(17)
    # CPython 3.14.10 outputs for the same seed and call sequence.
    assert r.uniform(5, -3) == 0.8241287223000544
    equal_uniform = r.uniform(a=4, b=4)
    assert equal_uniform == 4.0 and isinstance(equal_uniform, float)
    assert r.triangular() == 0.8594560110212407
    assert r.triangular(-5) == -2.7167442544120513
    assert r.triangular(5, -3) == -0.26420724643376614
    assert r.triangular(5, -3, mode=2) == 0.43965191934641723
    assert r.triangular(high=4, mode=0) == 1.6723679233137565
    equal_default = r.triangular(4, 4, mode=None)
    assert equal_default == 4.0 and isinstance(equal_default, float)
    equal_explicit = r.triangular(4, 4, 9)
    assert equal_explicit == 4 and isinstance(equal_explicit, int)
    assert r.triangular(1, 2, 20) == 3.70171260246934
    for _ in range(10):
        reference.random()
    assert r.getstate() == reference.getstate()
    assert r.random() == reference.random() == 0.7463951961663844

    before = r.getstate()
    raises(TypeError, r.uniform, 1)
    raises(TypeError, r.uniform, 1, "invalid")
    raises(TypeError, r.triangular, 1, 2, 3, 4)
    assert r.getstate() == before
    raises(TypeError, r.triangular, 1, 2, "invalid")
    reference.random()
    assert r.getstate() == reference.getstate()

    r = TracedSampler(17)
    reference = Random(17)
    events.clear()
    assert r.uniform(0, 2) == 1.0439678194249864
    assert r.triangular(4, 4, 9) == 4
    assert events == ["random", "random"]
    reference.random()
    reference.random()
    assert r.getstate() == reference.getstate()


check_continuous_draws()


def check_gauss_stream_and_state():
    r = Random(17)
    reference = Random(17)
    before = r.getstate()
    raises(TypeError, r.gauss, 1, 2, 3)
    raises(TypeError, r.gauss, mean=1)
    assert r.getstate() == before

    first = r.gauss()
    assert isinstance(first, float)
    # The transcendental functions can differ in the last bits between libms.
    assert isclose(first, -1.7957207107381599, rel_tol=1e-14)
    snapshot = r.getstate()
    assert isclose(snapshot[2], -0.24963070978623944, rel_tol=1e-14)
    reference.random()
    reference.random()
    assert snapshot[1] == reference.getstate()[1]
    assert isclose(r.gauss(sigma=-2, mu=10), 10.499261419572479, rel_tol=1e-14)
    assert r.getstate() == (3, snapshot[1], None)
    assert r.random() == reference.random() == 0.9604947743238768

    restored = Random(0)
    restored.setstate(snapshot)
    assert restored.getstate() == snapshot
    assert restored.gauss(2) == 2 + snapshot[2]
    assert restored.getstate() == (3, snapshot[1], None)
    restored.setstate((3, snapshot[1], 0.0))
    assert restored.gauss() == 0.0
    assert restored.getstate() == (3, snapshot[1], None)

    restored.setstate(snapshot)
    restored.seed(17)
    assert restored.getstate() == before
    assert Random.gauss(self=restored) == first
    restored.seed(17)
    assert restored.gauss(sigma=0) == 0.0
    assert restored.getstate() == snapshot

    r.seed(17)
    raises(TypeError, r.gauss, mu=None)
    assert r.getstate() == snapshot
    raises(TypeError, r.gauss, sigma=None)
    assert r.getstate() == (3, snapshot[1], None)


class RebindingGaussian(Random):
    def random(self):
        events.append("original")
        self.random = lambda: events.append("replacement") or 0.75
        return 0.25


class ReseedingGaussian(Random):
    def random(self):
        events.append(self.getstate()[1][-1])
        if len(events) == 1:
            self.seed(31)
        return Random.random(self)


def check_gauss_callbacks():
    r = RebindingGaussian(17)
    reference = Random(17)
    events.clear()
    r.gauss()
    snapshot = r.getstate()
    assert snapshot[1] == reference.getstate()[1]
    assert events == ["original", "original"]
    assert r.gauss() == snapshot[2]
    assert events == ["original", "original"]
    r.gauss()
    assert events == ["original", "original", "replacement", "replacement"]

    r = ReseedingGaussian(17)
    reference = Random(31)
    events.clear()
    assert r.gauss() == reference.gauss()
    assert events == [624, 2]
    assert r.getstate() == reference.getstate()


check_gauss_stream_and_state()
check_gauss_callbacks()


def check_variate_stream_and_errors():
    r = Random(2)
    reference = Random(2)
    cached = 2.5
    r.setstate((3, r.getstate()[1], cached))
    before = r.getstate()
    raises(TypeError, r.normalvariate, 1, 2, 3)
    raises(TypeError, r.normalvariate, 1, mu=2)
    raises(TypeError, r.normalvariate, mean=1)
    raises(TypeError, r.expovariate, 1, 2)
    raises(TypeError, r.expovariate, 1, lambd=2)
    raises(TypeError, r.expovariate, rate=1)
    assert r.getstate() == before

    # CPython 3.14.10, including two rejected pairs before the first result.
    assert isclose(r.normalvariate(), 2.1798947785444143, rel_tol=1e-14)
    for i in range(6):
        reference.random()
    assert r.getstate() == (3, reference.getstate()[1], cached)
    assert r.gauss() == cached
    assert r.getstate() == reference.getstate()

    r.seed(17)
    reference.seed(17)
    r.getrandbits(623 * 32)
    reference.getrandbits(623 * 32)
    assert isclose(r.normalvariate(), -0.5934150010870809, rel_tol=1e-14)
    reference.random()
    reference.random()
    assert r.getstate() == reference.getstate()
    assert r.getstate()[1][-1] == 3

    r.seed(17)
    reference.seed(17)
    assert isclose(r.expovariate(), 0.7381108853678783, rel_tol=1e-14)
    reference.random()
    assert r.getstate() == reference.getstate()
    for rate in (0, -0.0, False):
        raises(ZeroDivisionError, r.expovariate, lambd=rate)
        reference.random()
        assert r.getstate() == reference.getstate()
    raises(TypeError, r.expovariate, None)
    reference.random()
    assert r.getstate() == reference.getstate()
    raises(OverflowError, r.expovariate, 1 << 4000)
    reference.random()
    assert r.getstate() == reference.getstate()

    for parameter in ("mu", "sigma"):
        r.seed(17)
        reference.seed(17)
        raises(TypeError, r.normalvariate, **{parameter: None})
        reference.random()
        reference.random()
        assert r.getstate() == reference.getstate()


def check_variate_callbacks_and_edges():
    class Scripted(Random):
        def __init__(self, draws):
            Random.__init__(self, 17)
            self.draws = draws

        def random(self):
            self.random = lambda: 0.5
            return self.draws.pop(0)

    r = Scripted([0.0, 0.99, 0.75, 0.25])
    result = Random.normalvariate(self=r, sigma=-2, mu=3)
    assert isclose(result, 1.856314820052391, rel_tol=1e-14)
    assert r.draws == []
    assert r.getstate() == Random(17).getstate()
    assert isclose(r.expovariate(lambd=-2), -0.34657359027997264, rel_tol=1e-14)

    r = Scripted([0.5, 0.25])
    assert r.normalvariate(10, 0) == 10.0 and r.draws == []
    assert isnan(Scripted([0.5, 0.25]).normalvariate(sigma=inf))
    assert isnan(Scripted([0.5, 0.25]).normalvariate(mu=nan))
    assert Scripted([0, nan, 0.5, 0.25]).normalvariate() == 0.0
    raises(ZeroDivisionError, Scripted([0.5, 1]).normalvariate)
    raises(ValueError, Scripted([0.5, 1.1]).normalvariate)

    assert copysign(1, Scripted([0]).expovariate()) == -1.0
    assert copysign(1, Scripted([0]).expovariate(-1)) == 1.0
    for rate in (inf, -inf):
        result = Scripted([0.5]).expovariate(rate)
        assert result == 0.0 and copysign(1, result) == copysign(1, rate)
    assert isnan(Scripted([0.5]).expovariate(nan))
    assert Scripted([0.5]).expovariate(5e-324) == inf
    raises(ValueError, Scripted([1]).expovariate, 0)

    class Reenter(Random):
        def __init__(self):
            Random.__init__(self, 17)
            self.positions = []

        def random(self):
            self.positions.append(self.getstate()[1][-1])
            if len(self.positions) == 1:
                self.seed(31)
                self.expovariate()
            return Random.random(self)

    r = Reenter()
    r.setstate((3, r.getstate()[1], object()))
    reference = Random(31)
    reference.expovariate()
    assert r.normalvariate() == reference.normalvariate()
    assert r.positions == [624, 624, 4]
    assert r.getstate() == reference.getstate()


check_variate_stream_and_errors()
check_variate_callbacks_and_edges()


def check_lognormvariate_stream_and_errors():
    r = Random(2)
    reference = Random(2)
    cached = 2.5
    r.setstate((3, r.getstate()[1], cached))
    before = r.getstate()
    raises(TypeError, r.lognormvariate)
    raises(TypeError, r.lognormvariate, 1)
    raises(TypeError, r.lognormvariate, 1, 2, 3)
    raises(TypeError, r.lognormvariate, 1, mu=2, sigma=3)
    raises(TypeError, r.lognormvariate, mean=1, sigma=2)
    assert r.getstate() == before

    # CPython 3.14.10, including two rejected pairs before the first result.
    assert isclose(r.lognormvariate(sigma=-2, mu=3), 0.25671479507830786,
                   rel_tol=1e-14)
    for i in range(6):
        reference.random()
    assert r.getstate() == (3, reference.getstate()[1], cached)

    r.seed(17)
    reference.seed(17)
    r.getrandbits(623 * 32)
    reference.getrandbits(623 * 32)
    assert isclose(r.lognormvariate(0, 1), 0.552437485125007, rel_tol=1e-14)
    reference.random()
    reference.random()
    assert r.getstate() == reference.getstate()
    assert r.getstate()[1][-1] == 3

    r.seed(17)
    before = r.getstate()
    reference.seed(17)
    reference.random()
    reference.random()
    after = reference.getstate()
    for case in ((0, 1.0), (inf, inf), (-inf, 0.0), (-1000, 0.0)):
        r.setstate(before)
        result = Random.lognormvariate(self=r, mu=case[0], sigma=0)
        assert result == case[1]
        assert copysign(1, result) == 1.0
        assert r.getstate() == after
    r.setstate(before)
    assert isnan(r.lognormvariate(nan, 0))
    assert r.getstate() == after
    for case in ((OverflowError, 1000, 0), (TypeError, None, 1), (TypeError, 0, None)):
        r.setstate(before)
        raises(case[0], r.lognormvariate, case[1], case[2])
        assert r.getstate() == after


def check_lognormvariate_callbacks():
    events = []
    original_exp = random_module._exp
    marker = object()

    def unexpected_exp(value):
        raise AssertionError("unexpected exp call")

    def record_exp(value):
        events.append(("exp", value))
        return original_exp(value)

    class Override(Random):
        def random(self):
            raise AssertionError("unexpected draw")

        def normalvariate(self, mu, sigma, /):
            self.events.append(("normal", mu, sigma))
            random_module._exp = self.replacement_exp
            return 0

    r = Override(17)
    r.events = events
    r.replacement_exp = unexpected_exp
    before = r.getstate()
    failure = ValueError("normal callback failed")

    def fail(mu, sigma):
        raise failure

    try:
        random_module._exp = record_exp
        assert r.lognormvariate(sigma=None, mu=marker) == 1.0
        assert events == [("normal", marker, None), ("exp", 0)]
        r.normalvariate = fail
        try:
            r.lognormvariate(0, 1)
        except ValueError as caught:
            assert caught is failure
        else:
            raise AssertionError("normal callback exception did not propagate")
    finally:
        random_module._exp = original_exp

    r.normalvariate = lambda mu, sigma: "not numeric"
    raises(TypeError, r.lognormvariate, 0, 1)
    assert r.getstate() == before


check_lognormvariate_stream_and_errors()
check_lognormvariate_callbacks()


def check_randbytes():
    generator = Random(8675309)
    before = generator.getstate()
    assert generator.randbytes(0) == b""
    assert generator.getstate() == before
    assert generator.randbytes(n=16) == (
        b"\x33\xa8\xf9\x66\xf4\xa4\xd0\x36\x19\x8f\x9f\x82\x02\x6f\x65\xf0"
    )
    assert generator.getstate()[1][-1] == 4

    reference = Random(8675309)
    generator.setstate(before)
    for size in (False, True, 3, 4, 5, 8, 9):
        result = generator.randbytes(size)
        assert result.__class__ is bytes
        assert result == reference.getrandbits(size * 8).to_bytes(size, "little")
        assert generator.getstate() == reference.getstate()

    before = generator.getstate()
    raises(TypeError, generator.randbytes)
    raises(TypeError, generator.randbytes, 1, 2)
    raises(TypeError, generator.randbytes, 1.0)
    raises(TypeError, generator.randbytes, "2")
    raises(ValueError, generator.randbytes, -1)
    raises(OverflowError, generator.randbytes, 1 << 61)
    assert generator.getstate() == before

    class Override(Random):
        def __init__(self):
            self.widths = []
            self.result = 0

        def getrandbits(self, width):
            self.widths.append(width)
            return self.result

    override = Override()
    assert override.randbytes(0) == b""
    override.result = 0x0201
    assert override.randbytes(3) == b"\x01\x02\x00"
    raises(OverflowError, override.randbytes, 1)
    raises(ValueError, override.randbytes, -1)
    raises(TypeError, override.randbytes, 1.5)
    assert override.widths == [0, 24, 8, -8, 12.0]
    assert override.widths[-1].__class__ is float


check_randbytes()


from random import *


def mixed_module_draws(generator):
    seq = list("abcdef")
    draws = (
        generator.random(),
        generator.getrandbits(33),
        generator.randrange(start=30, stop=-10, step=-3),
        generator.randint(a=3, b=20),
        generator.choice(seq=seq),
        generator.choices(seq, weights=[1, 2, 3, 4, 5, 6], k=4),
        generator.sample(seq, k=4, counts=[1, 2, 3, 4, 5, 6]),
    )
    assert generator.shuffle(x=seq) is None
    return draws, seq


def check_module_generator():
    exports = ("Random", "choice", "choices", "expovariate", "gauss", "getrandbits",
               "getstate", "lognormvariate", "normalvariate", "randbytes", "randint",
               "random", "randrange", "sample", "seed", "setstate", "shuffle",
               "triangular", "uniform")
    assert random_module.__all__ == exports
    raises(NameError, lambda: _inst)
    raises(NameError, lambda: _random)
    assert Random is random_module.Random
    receiver = seed.__self__
    for name in exports[1:]:
        alias = globals()[name]
        assert alias is getattr(random_module, name)
        assert alias.__self__ is receiver
        assert alias.__func__ is getattr(Random, name)

    seed(a=20261212, version=2)
    reference = Random(20261212)
    start = getstate()
    assert start == random_module.getstate() == reference.getstate()
    raises(TypeError, random, 1)
    raises(TypeError, getrandbits, k=1)
    raises(TypeError, sample, "abc", 1, None)
    raises(TypeError, choices, "abc", None, None)
    assert getstate() == start

    actual = mixed_module_draws(random_module)
    assert reference.getstate() == start
    assert actual == mixed_module_draws(reference)
    # CPython 3.14.10 outputs and MT position after the mixed sequence.
    assert actual == (
        (0.27011252922052764, 1306512112, 27, 8, "f", ["e", "e", "e", "e"],
         ["a", "b", "c", "e"]),
        ["a", "e", "c", "b", "d", "f"],
    )
    end = getstate()
    assert end == reference.getstate()
    assert end[1][-1] == 27

    setstate(state=start)
    assert getstate() == start
    assert mixed_module_draws(random_module) == actual
    assert getstate() == end

    assert randbytes(n=5) == reference.randbytes(n=5)
    assert getstate() == reference.getstate()
    assert uniform(a=2, b=-1) == reference.uniform(a=2, b=-1)
    assert triangular(high=4, mode=1) == reference.triangular(high=4, mode=1)
    assert getstate() == reference.getstate()
    assert gauss(mu=2) == reference.gauss(mu=2)
    assert getstate() == reference.getstate()
    assert random() == reference.random()
    assert gauss(sigma=3) == reference.gauss(sigma=3)
    assert getstate() == reference.getstate()
    assert expovariate(lambd=-2) == reference.expovariate(lambd=-2)
    assert normalvariate(sigma=2) == reference.normalvariate(sigma=2)
    assert lognormvariate(2, sigma=1) == reference.lognormvariate(2, sigma=1)
    assert getstate() == reference.getstate()


check_module_generator()
