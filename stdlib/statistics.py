"""A statistics subset using CloverVM's existing iterable and numeric protocols.

Median and quantile ordering delegate to sorted, including its intentional
divergence from CPython for NaNs and other inconsistently ordered values.
Grouped median uses the existing bisection and float conversion behavior.
Counting inherits dictionary key support.
Decimal, Fraction and the remaining statistics APIs are outside this module's
current scope. Quantiles preserve exact integer intermediates and existing
binary64 arithmetic; weighted float operations can overflow or yield NaNs.
The number of intervals inherits the existing range/index conversion limits.
Geometric mean streams logarithms with compensated summation and inherits
platform log/exp accuracy and builtin numeric payload conversion limits.
Unweighted fmean uses the builtin numeric conversions of math.fsum.
Covariance makes two passes over sized inputs and uses a compensated dot product.
Pearson correlation uses the same dot product on materialized centered samples.
Variance and standard deviation stream builtin numeric payloads with exact
integer accumulation. A supplied center uses ordinary subtraction and
multiplication before accumulation.
"""

# Median algorithms adapted from CPython's Lib/statistics.py at v3.14.5.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

import math as _math
from bisect import bisect_left as _bisect_left, bisect_right as _bisect_right
from math import exp as _exp, fsum as _fsum, log as _log

__all__ = (
    "StatisticsError", "median", "median_low", "median_high", "median_grouped",
    "mode", "multimode",
    "quantiles", "fmean", "geometric_mean", "variance", "pvariance", "stdev", "pstdev",
    "covariance", "correlation",
)


class StatisticsError(ValueError):
    """An error in the supplied statistical data."""


class _CountedSamples:
    """Count samples as fsum pulls them from an unsized source."""

    def __init__(self, data):
        self._source = iter(data)
        self.count = 0

    def __iter__(self):
        return self

    def __next__(self):
        sample = next(self._source)
        self.count += 1
        return sample


# Unweighted fmean policy adapted from CPython Lib/statistics.py at v3.14.10.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.
def fmean(data, weights=None):
    """Return the floating-point arithmetic mean of an iterable.

    Empty data raises StatisticsError. The supported weights argument is None.
    """
    if weights is not None:
        raise NotImplementedError("weighted fmean is not supported")
    try:
        count = len(data)
    except TypeError:
        samples = _CountedSamples(data)
        total = _fsum(samples)
        count = samples.count
    else:
        total = _fsum(data)
    if count == 0:
        raise StatisticsError("fmean requires at least one data point")
    return total / count


# The pass order is adapted from CPython's Lib/statistics.py at v3.14.10.
# The float dot product is adapted from CPython's Modules/mathmodule.c at
# 666c0840dcac9941fa41ec619fef8d45cd849a0b.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.
def _two_sum(a, b):
    """Split a binary64 sum into its rounded value and rounding error."""
    high = a + b
    b_part = high - a
    return high, (a - (high - b_part)) + (b - b_part)


def _finish_dot(high, low, tail):
    result = _two_sum(low, high)
    return tail + result[1] + result[0]


def _dot(x, y, x_mean=None, y_mean=None):
    xs = iter(x)
    ys = iter(y)
    center = x_mean is not None
    exhausted = []
    high = 0.0
    low = 0.0
    tail = 0.0
    compensated = True
    while True:
        # For covariance, center each sample before advancing the other input,
        # as the two generators feeding CPython's sumprod do.
        try:
            left = next(xs, exhausted)
            if center and left is not exhausted:
                left = left - x_mean
            right = next(ys, exhausted)
            if center and right is not exhausted:
                right = right - y_mean
        except StopIteration:
            raise RuntimeError("generator raised StopIteration")

        if left is exhausted or right is exhausted:
            if left is not right:
                raise ValueError("Inputs are not the same length")
            if compensated:
                return _finish_dot(high, low, tail)
            return total

        product = left * right
        if compensated:
            if left.__class__ is float and right.__class__ is float:
                pair = _two_sum(high, product)
                if _math.isfinite(pair[0]):
                    # Accumulate both product and addition rounding errors.
                    product_error = _math.fma(left, right, -product)
                    lower = _two_sum(low, product_error)
                    carry = _two_sum(lower[0], pair[1])
                    high = pair[0]
                    low = carry[0]
                    tail = tail + lower[1] + carry[1]
                    continue
            # Finish the finite prefix before switching to ordinary arithmetic.
            total = _finish_dot(high, low, tail)
            compensated = False
        total = total + product


def covariance(x, y, /):
    """Return the sample covariance of two equally sized numeric inputs.

    Each input must have at least two samples and support two traversals.
    """
    n = len(x)
    if len(y) != n:
        raise StatisticsError("covariance requires that both inputs have same number of data points")
    if n < 2:
        raise StatisticsError("covariance requires at least two data points")
    x_mean = _fsum(x) / n
    y_mean = _fsum(y) / n
    return _dot(x, y, x_mean, y_mean) / (n - 1)


# Pearson correlation and its denominator are adapted from CPython's
# Lib/statistics.py at v3.14.10.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.
def _sqrtprod(x, y):
    root = _math.sqrt(x * y)
    if not _math.isfinite(root):
        if _math.isinf(root) and _math.isfinite(x) and _math.isfinite(y):
            scale = _math.ldexp(1.0, -512)
            return _sqrtprod(scale * x, scale * y) / scale
        return root
    if root == 0.0:
        if x != 0.0 and y != 0.0:
            scale = _math.ldexp(1.0, 537)
            return _sqrtprod(scale * x, scale * y) / scale
        return root
    # Recover the error in the squared root before applying the correction.
    residual = _dot((x, root), (y, -root))
    return root + residual / (2.0 * root)


def _center_samples(data, mean):
    centered = []
    for sample in data:
        centered.append(sample - mean)
    return centered


def correlation(x, y, /, *, method="linear"):
    """Return Pearson's correlation coefficient of two sized numeric inputs.

    Both inputs must support two traversals and report at least two samples.
    The supported method is "linear".
    """
    n = len(x)
    if len(y) != n:
        raise StatisticsError("correlation requires that both inputs have same number of data points")
    if n < 2:
        raise StatisticsError("correlation requires at least two data points")
    if method not in {"linear": None, "ranked": None}:
        raise ValueError("Unknown method: " + repr(method))
    if method == "ranked":
        raise NotImplementedError("ranked correlation is not supported")

    x_mean = _fsum(x) / n
    y_mean = _fsum(y) / n
    x = _center_samples(x, x_mean)
    y = _center_samples(y, y_mean)
    cross = _dot(x, y)
    x_squares = _dot(x, x)
    y_squares = _dot(y, y)
    try:
        return cross / _sqrtprod(x_squares, y_squares)
    except ZeroDivisionError:
        raise StatisticsError("at least one of the inputs is constant")


# Geometric mean policy adapted from CPython Lib/statistics.py at v3.14.10.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.
class _GeometricMeanLogs:
    """Stream logs while retaining the reference generator's validation order."""

    def __init__(self, data):
        try:
            self._source = iter(data)
        except StopIteration:
            # Acquiring the source occurs inside CPython's generator.
            raise RuntimeError("generator raised StopIteration")
        self.count = 0
        self.found_zero = False
        self._current = None

    def __iter__(self):
        return self

    def __next__(self):
        if self._source is None:
            raise StopIteration
        try:
            while True:
                # Keep the previous input alive during source reentry, as the
                # reference's suspended generator does. No input history grows.
                self._current = next(self._source)
                x = self._current
                self.count += 1
                try:
                    # Separate branches truth-test a comparison result once,
                    # without materializing a short-circuit expression value.
                    if x > 0.0:
                        positive = True
                    elif _math.isnan(x):
                        positive = True
                    else:
                        positive = False
                        if x == 0.0:
                            self.found_zero = True
                        else:
                            raise StatisticsError('No negative inputs allowed', x)
                except StopIteration:
                    raise RuntimeError("generator raised StopIteration")
                if positive:
                    # log belongs outside generator validation: in CPython it
                    # is the map callback, so its exceptions propagate directly.
                    return _log(x)
        except BaseException:
            self._source = None
            self._current = None
            raise


def geometric_mean(data):
    """Return a float geometric mean using compensated sums of logarithms.

    Empty and negative data raise StatisticsError. Zeros are allowed; NaNs and
    infinity follow CPython 3.14.10 policy. Accuracy inherits math.log/fsum/exp.
    """
    logs = _GeometricMeanLogs(data)
    total = _fsum(logs)
    if logs.count == 0:
        raise StatisticsError('Must have a non-empty dataset')
    if _math.isnan(total):
        return _math.nan
    if logs.found_zero:
        return _math.nan if total == _math.inf else 0.0
    return _exp(total / logs.count)


def _spread_payload(value):
    if isinstance(value, int):
        return int.__int__(value)
    if isinstance(value, float):
        return float.__float__(value)
    raise TypeError("statistics requires an int or float")


# The supplied-center evaluation order and scaled rational square-root
# algorithm are adapted from CPython Lib/statistics.py at v3.14.10.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.
def _spread(data, center, correction, root, name):
    centered = center is not None
    count = 0
    scale = 1
    total = 0
    squares = 0
    has_float = False
    special = None
    for value in data:
        value = _spread_payload(value)
        if centered:
            if count == 0:
                center = _spread_payload(center)
            delta = value - center
            value = delta * delta
        count += 1
        term_is_float = isinstance(value, float)
        if term_is_float:
            has_float = True
            if not _math.isfinite(value):
                if special is None:
                    special = 0.0
                special += value
                continue
        # Keep consuming and evaluating terms so later errors still surface.
        if special is not None:
            continue
        if term_is_float:
            ratio = float.as_integer_ratio(value)
            numerator = ratio[0]
            denominator = ratio[1]
        else:
            numerator = value
            denominator = 1

        # All denominators are powers of two. Rescale only when a new
        # denominator exceeds the largest one seen so far.
        if denominator > scale:
            factor = denominator // scale
            if centered:
                squares *= factor
            else:
                total *= factor
                squares *= factor * factor
            scale = denominator
        elif denominator < scale:
            numerator *= scale // denominator
        if centered:
            squares += numerator
        else:
            total += numerator
            squares += numerator * numerator

    divisor = count - correction
    if divisor < 1:
        if correction == 0:
            raise StatisticsError(name + " requires at least one data point")
        raise StatisticsError(name + " requires at least two data points")
    if special is not None:
        if root:
            raise ValueError("inf or nan encountered in data")
        return special

    if centered:
        numerator = squares
        denominator = divisor * scale
    else:
        # The cancellation here is exact because both terms are integers.
        numerator = count * squares - total * total
        denominator = count * divisor * scale * scale
    if root:
        return _sqrt_spread_ratio(numerator, denominator)
    if not has_float and numerator % denominator == 0:
        return numerator // denominator
    return numerator / denominator


def _sqrt_spread_ratio(numerator, denominator):
    if numerator == 0:
        return 0.0
    # Scale the ratio by 2**(-2*shift). With 109 = 2*53 + 3,
    # the integer root retains guard bits for the final binary64 rounding.
    shift = (numerator.bit_length() - denominator.bit_length() - 109) // 2
    if shift >= 0:
        denominator <<= 2 * shift
    else:
        numerator <<= -2 * shift
    root = _math.isqrt(numerator // denominator)
    # Preserve exact roots. For inexact roots, make the low bit sticky.
    if root % 2 == 0 and root * root * denominator != numerator:
        root += 1
    if shift >= 0:
        return (root << shift) / 1
    return root / (1 << -shift)


def variance(data, xbar=None):
    """Return the sample variance about the optional mean xbar."""
    return _spread(data, xbar, 1, False, "variance")


def pvariance(data, mu=None):
    """Return the population variance about the optional mean mu."""
    return _spread(data, mu, 0, False, "pvariance")


def stdev(data, xbar=None):
    """Return the sample standard deviation about the optional mean xbar."""
    return _spread(data, xbar, 1, True, "stdev")


def pstdev(data, mu=None):
    """Return the population standard deviation about the optional mean mu."""
    return _spread(data, mu, 0, True, "pstdev")


def median(data):
    """Return the middle value, averaging the two middle values for even data."""
    values = sorted(data)
    n = len(values)
    if n == 0:
        raise StatisticsError("no median for empty data")
    middle = n // 2
    if n % 2:
        return values[middle]
    return (values[middle - 1] + values[middle]) / 2


def median_low(data):
    """Return the original lower middle data point."""
    values = sorted(data)
    n = len(values)
    if n == 0:
        raise StatisticsError("no median for empty data")
    return values[(n - 1) // 2]


def median_high(data):
    """Return the original upper middle data point."""
    values = sorted(data)
    n = len(values)
    if n == 0:
        raise StatisticsError("no median for empty data")
    return values[n // 2]


# Grouped median adapted from CPython's Lib/statistics.py at v3.14.10.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.
def median_grouped(data, interval=1.0):
    """Estimate the median of an iterable of midpoints of equal-width bins.

    The interval gives the bin width. The caller supplies midpoints spaced
    at multiples of the interval. Empty data raises StatisticsError.
    """
    values = sorted(data)
    n = len(values)
    if n == 0:
        raise StatisticsError("no median for empty data")

    midpoint = values[n // 2]
    start = _bisect_left(values, midpoint)
    end = _bisect_right(values, midpoint, lo=start)

    try:
        interval = float(interval)
        midpoint = float(midpoint)
    except ValueError:
        raise TypeError("Value cannot be converted to a float")

    lower = midpoint - interval / 2.0
    return lower + interval * (n / 2 - start) / (end - start)


def _counts(data):
    counts = {}
    for value in data:
        # One lookup per input, without rehashing to update the count. The dict
        # retains the first equal key; selection never hashes keys again.
        # Equality probe counts can differ from CPython's Counter accelerator.
        cell = counts.setdefault(value, [0])
        cell[0] += 1
    return counts


def mode(data):
    """Return the most frequent value, choosing the first encountered tie."""
    counts = _counts(data)
    if not counts:
        raise StatisticsError("no mode for empty data")
    best_count = 0
    for pair in counts.items():
        count = pair[1][0]
        if count > best_count:
            best = pair[0]
            best_count = count
    return best


def multimode(data):
    """Return all most frequent values in first-encounter order."""
    counts = _counts(data)
    result = []
    best_count = 0
    for pair in counts.items():
        count = pair[1][0]
        if count > best_count:
            result = [pair[0]]
            best_count = count
        elif count == best_count:
            result.append(pair[0])
    return result


# Quantile algorithm adapted from CPython Lib/statistics.py at v3.14.10.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.
def quantiles(data, *, n=4, method='exclusive'):
    """Return n-1 cut points using exclusive or inclusive interpolation."""
    if n < 1:
        raise StatisticsError('n must be at least 1')

    data = sorted(data)

    ld = len(data)
    if ld < 2:
        if ld == 1:
            # Preserve references, without requiring list repetition.
            result = []
            for i in range(n - 1):
                result.append(data[0])
            return result
        raise StatisticsError('must have at least one data point')

    if method == 'inclusive':
        m = ld - 1
        result = []
        for i in range(1, n):
            # divmod is unavailable; both operations use exact builtin integers.
            j = i * m // n
            delta = i * m % n
            interpolated = (data[j] * (n - delta) + data[j + 1] * delta) / n
            result.append(interpolated)
        return result

    if method == 'exclusive':
        m = ld + 1
        result = []
        for i in range(1, n):
            j = i * m // n
            j = 1 if j < 1 else ld - 1 if j > ld - 1 else j
            delta = i * m - j * n  # Exact integer arithmetic after clamping.
            interpolated = (data[j - 1] * (n - delta) + data[j] * delta) / n
            result.append(interpolated)
        return result

    raise ValueError('Unknown method: ' + repr(method))
