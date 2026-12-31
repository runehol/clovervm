"""Deterministic, non-cryptographic MT19937 generators.

Integer seeds and the supported draw methods reproduce CPython 3.14.10.
The module functions share a generator seeded from the system entropy device
at import. An omitted seed or None reseeds from the same device.
"""

import _random
from _io import FileIO as _FileIO
from bisect import bisect_right as _bisect_right
from itertools import accumulate as _accumulate, repeat as _repeat
from math import cos as _cos, exp as _exp, floor as _floor, isfinite as _isfinite
from math import log as _log
from math import sin as _sin, sqrt as _sqrt, tau as _tau

__all__ = (
    "Random", "choice", "choices", "expovariate", "gauss", "getrandbits", "getstate",
    "lognormvariate", "normalvariate", "randbytes", "randint", "random", "randrange",
    "sample", "seed", "setstate", "shuffle", "triangular", "uniform",
)
_NV_MAGICCONST = 4 * _exp(-0.5) / _sqrt(2.0)
_ONE = 1
_ENTROPY_BYTES = 624 * 4
_SSIZE_MAX = (1 << 63) - 1


def _read_seed():
    with _FileIO("/dev/urandom", "rb") as source:
        seed = b""
        while len(seed) < _ENTROPY_BYTES:
            chunk = source.read(_ENTROPY_BYTES - len(seed))
            if not chunk:
                raise OSError("could not read enough bytes from /dev/urandom")
            seed += chunk
    return seed


def _index(value):
    if not isinstance(value, int):
        raise TypeError("expected an integer")
    return int.__index__(value)


# Sampling and weighted-choice algorithms adapted from CPython's Lib/random.py
# at v3.14.10. Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.
def _sample(randbelow, population, n, k):
    # None represents the virtual population of indices used by counts.
    if not 0 <= k <= n:
        raise ValueError("Sample larger than population or is negative")
    k = _index(k)
    setsize = 21
    if k > 5:
        table_size = 1
        while table_size < 3 * k:
            table_size *= 4
        setsize += table_size

    result = []
    if n <= setsize:
        pool = list(range(n)) if population is None else list(population)
        for _ in _repeat(None, k):
            j = randbelow(n)
            result.append(pool[j])
            n -= 1
            pool[j] = pool[n]
    else:
        selected = {}
        for _ in _repeat(None, k):
            j = randbelow(n)
            while j in selected:
                j = randbelow(n)
            selected[j] = None
            result.append(j if population is None else population[j])
    return result


class Random:
    """Independent MT19937 generator seeded by an integer or OS entropy."""

    VERSION = 3

    def __init__(self, x=None):
        self.seed(x)

    def seed(self, a=None, version=2):
        """Replace the generator state. Integer seeds use every magnitude bit."""
        if a is None:
            engine = _random.seed_from_entropy(_read_seed())
        else:
            engine = _random.seed_from_int(a)
        self._state = (engine, None)

    def random(self, /):
        """Return a random float in the half-open interval [0, 1)."""
        return _random.random(self._state[0])

    def getrandbits(self, k, /):
        """Return a nonnegative integer with k random bits."""
        return _random.getrandbits(self._state[0], k)

    def randbytes(self, n):
        """Return n random bytes for non-cryptographic use."""
        return self.getrandbits(n * 8).to_bytes(n, "little")

    def _randbelow(self, n):
        width = n.bit_length()
        result = self.getrandbits(width)
        while result >= n:
            result = self.getrandbits(width)
        return result

    def randrange(self, start, stop=None, step=_ONE):
        """Choose one element of the given integer range."""
        first = _index(start)
        if stop is None:
            if step is not _ONE:
                raise TypeError("Missing a non-None stop argument")
            if first <= 0:
                raise ValueError("empty range for randrange()")
            return self._randbelow(first)

        width = _index(stop) - first
        stride = _index(step)
        if stride == 1:
            if width <= 0:
                raise ValueError("empty range for randrange()")
            return first + self._randbelow(width)
        if stride > 0:
            count = (width + stride - 1) // stride
        elif stride < 0:
            count = (width + stride + 1) // stride
        else:
            raise ValueError("zero step for randrange()")
        if count <= 0:
            raise ValueError("empty range for randrange()")
        return first + stride * self._randbelow(count)

    def randint(self, a, b):
        """Return a random integer between a and b, inclusive."""
        a = _index(a)
        b = _index(b)
        if b < a:
            raise ValueError("empty range for randint()")
        return a + self._randbelow(b - a + 1)

    def choice(self, seq):
        """Choose an element from a nonempty sequence."""
        # CPython checks the length separately for emptiness and for the draw.
        if not len(seq):
            raise IndexError("Cannot choose from an empty sequence")
        return seq[self._randbelow(len(seq))]

    def shuffle(self, x):
        """Shuffle the sequence in place and return None."""
        randbelow = self._randbelow
        i = len(x) - 1
        while i > 0:
            j = randbelow(i + 1)
            item_j = x[j]
            item_i = x[i]
            x[i] = item_j
            x[j] = item_i
            i -= 1

    def sample(self, population, k, *, counts=None):
        """Return k selections without replacement, in selection order."""
        if not isinstance(population, (list, tuple, str, bytes, bytearray)):
            raise TypeError("Population must be a sequence")
        n = len(population)
        if counts is None:
            return _sample(self._randbelow, population, n, k)

        cumulative = list(_accumulate(counts))
        if len(cumulative) != n:
            raise ValueError("The number of counts does not match the population")
        total = cumulative.pop() if cumulative else 0
        if not isinstance(total, int):
            raise TypeError("Counts must be integers")
        if total < 0:
            raise ValueError("Counts must be non-negative")
        if total > _SSIZE_MAX:
            raise OverflowError("Python int too large to convert to C ssize_t")

        selections = _sample(self._randbelow, None, _index(total), k)
        result = []
        for index in selections:
            result.append(population[_bisect_right(cumulative, index)])
        return result

    def choices(self, population, weights=None, *, cum_weights=None, k=1):
        """Return k selections with replacement, optionally weighted."""
        random = self.random
        n = len(population)
        result = []
        if cum_weights is None:
            if weights is None:
                n += 0.0
                for _ in _repeat(None, k):
                    result.append(population[_floor(random() * n)])
                return result
            cum_weights = list(_accumulate(weights))
        elif weights is not None:
            raise TypeError("Cannot specify both weights and cumulative weights")

        if len(cum_weights) != n:
            raise ValueError("The number of weights does not match the population")
        total = cum_weights[-1] + 0.0
        if total <= 0.0:
            raise ValueError("Total of weights must be greater than zero")
        if not _isfinite(total):
            raise ValueError("Total of weights must be finite")

        # Exclude the final bound so rounding up to total stays in range.
        hi = n - 1
        for _ in _repeat(None, k):
            index = _bisect_right(cum_weights, random() * total, 0, hi)
            result.append(population[index])
        return result

    # Adapted from CPython's Lib/random.py at v3.14.10.
    # Copyright (c) Python Software Foundation. Licensed under the PSF License Agreement.
    def uniform(self, a, b):
        """Return a uniform draw between a and b, inclusive up to rounding."""
        return a + (b - a) * self.random()

    def triangular(self, low=0.0, high=1.0, mode=None):
        """Return a triangular draw with the mode defaulting to the midpoint."""
        draw = self.random()
        try:
            fraction = 0.5 if mode is None else (mode - low) / (high - low)
        except ZeroDivisionError:
            return low
        if draw > fraction:
            draw = 1.0 - draw
            fraction = 1.0 - fraction
            previous_low = low
            low = high
            high = previous_low
        return low + (high - low) * _sqrt(draw * fraction)

    # Adapted from CPython's Lib/random.py at v3.14.10.
    # Copyright (c) Python Software Foundation. Licensed under the PSF License Agreement.
    def gauss(self, mu=0.0, sigma=1.0):
        """Return a Gaussian draw with mean mu and standard deviation sigma."""
        draw = self.random
        state = self._state
        z = state[1]
        if z is None:
            angle = draw() * _tau
            radius = _sqrt(-2.0 * _log(1.0 - draw()))
            z = _cos(angle) * radius
            cached = _sin(angle) * radius
            # A draw callback can replace the engine by reseeding or restoring.
            self._state = (self._state[0], cached)
        else:
            self._state = (state[0], None)
        return mu + z * sigma

    # Adapted from CPython's Lib/random.py at v3.14.10.
    # Copyright (c) Python Software Foundation. Licensed under the PSF License Agreement.
    def normalvariate(self, mu=0.0, sigma=1.0):
        """Return a normal draw with mean mu and standard deviation sigma."""
        draw = self.random
        # Kinderman and Monahan's ratio-of-uniforms rejection method.
        while True:
            u1 = draw()
            u2 = 1.0 - draw()
            z = _NV_MAGICCONST * (u1 - 0.5) / u2
            if z * z / 4.0 <= -_log(u2):
                return mu + z * sigma

    # Adapted from CPython's Lib/random.py at v3.14.10.
    # Copyright (c) Python Software Foundation. Licensed under the PSF License Agreement.
    def lognormvariate(self, mu, sigma):
        """Return a log-normal draw with underlying normal parameters mu and sigma."""
        return _exp(self.normalvariate(mu, sigma))

    def expovariate(self, lambd=1.0):
        """Return an exponential draw with rate lambd, the inverse mean."""
        return -_log(1.0 - self.random()) / lambd

    def getstate(self):
        """Return a portable snapshot of the generator."""
        state = self._state
        return (3, _random.getstate(state[0]), state[1])

    def setstate(self, state):
        """Restore a version-3 or legacy version-2 snapshot."""
        if not isinstance(state, tuple):
            raise TypeError("random state must be a tuple")
        if tuple.__len__(state) != 3:
            raise ValueError("random state must have three entries")
        version = _index(tuple.__getitem__(state, 0))
        if version != 3 and version != 2:
            raise ValueError("unsupported random state version")
        engine = _random.restore_state(tuple.__getitem__(state, 1), version == 2)
        self._state = (engine, tuple.__getitem__(state, 2))


_inst = Random()
choice = _inst.choice
choices = _inst.choices
expovariate = _inst.expovariate
gauss = _inst.gauss
getrandbits = _inst.getrandbits
getstate = _inst.getstate
lognormvariate = _inst.lognormvariate
normalvariate = _inst.normalvariate
randbytes = _inst.randbytes
randint = _inst.randint
random = _inst.random
randrange = _inst.randrange
sample = _inst.sample
seed = _inst.seed
setstate = _inst.setstate
shuffle = _inst.shuffle
triangular = _inst.triangular
uniform = _inst.uniform
