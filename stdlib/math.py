import _math
from builtins import __clover_runtime_type__ as _runtime_type


e = 2.718281828459045
pi = 3.141592653589793
tau = 6.283185307179586
inf = 1e1000
nan = inf - inf

acos = _math.acos
acosh = _math.acosh
asin = _math.asin
asinh = _math.asinh
atan = _math.atan
atan2 = _math.atan2
atanh = _math.atanh
cbrt = _math.cbrt
copysign = _math.copysign
cos = _math.cos
cosh = _math.cosh
erf = _math.erf
erfc = _math.erfc
exp = _math.exp
exp2 = _math.exp2
expm1 = _math.expm1
fabs = _math.fabs
fma = _math.fma
fmod = _math.fmod
frexp = _math.frexp
gamma = _math.gamma
ldexp = _math.ldexp
lgamma = _math.lgamma
log10 = _math.log10
log1p = _math.log1p
log2 = _math.log2
modf = _math.modf
pow = _math.pow
remainder = _math.remainder
sin = _math.sin
sinh = _math.sinh
sqrt = _math.sqrt
tan = _math.tan
tanh = _math.tanh
ulp = _math.ulp


def ceil(x, /):
    """Return the ceiling of x, as an integer."""
    if isinstance(x, int):
        return int(x)
    return float.__ceil__(x)


def floor(x, /):
    """Return the floor of x, as an integer."""
    if isinstance(x, int):
        return int(x)
    return float.__floor__(x)


def trunc(x, /):
    """Truncate x toward zero."""
    if isinstance(x, int):
        return int(x)
    return float.__trunc__(x)


def _abs(x):
    if x < 0:
        return -x
    return x


def _as_builtin_int(value):
    if not isinstance(value, int):
        raise TypeError
    return int(value)


def _require_nonnegative(value):
    if value < 0:
        raise ValueError


def degrees(x):
    return x * 180.0 / pi


def radians(x):
    return x * pi / 180.0


def isfinite(x):
    return not isinf(x) and not isnan(x)


def isinf(x):
    if x == inf:
        return True
    if x == -inf:
        return True
    return False


def isnan(x):
    x = _as_real(x)
    return x != x


def isclose(a, b, rel_tol=1e-09, abs_tol=0.0):
    if rel_tol < 0.0:
        raise ValueError
    if abs_tol < 0.0:
        raise ValueError
    if a == b:
        return True
    if isinf(a):
        return False
    if isinf(b):
        return False
    if isnan(a):
        return False
    if isnan(b):
        return False
    diff = _abs(b - a)
    if diff <= _abs(rel_tol * b):
        return True
    if diff <= _abs(rel_tol * a):
        return True
    if diff <= abs_tol:
        return True
    return False


def _log(x):
    if isinstance(x, int):
        # Read the builtin payload, bypassing subclass arithmetic/conversion.
        x = int.__int__(x)
        if x <= 0:
            raise ValueError("math domain error")
        try:
            number = float(x)
        except OverflowError:
            # Integer true division rounds the normalized ratio to binary64
            # without first converting the entire integer to a float.
            exponent = int.bit_length(x)
            mantissa = x / (1 << exponent)
            if mantissa == 1.0:
                mantissa = 0.5
                exponent = exponent + 1
            return _math.log(mantissa) + _math.log(2.0) * exponent
        return _math.log(number)
    return _math.log(x)


def log(x, base=None):
    if base is None:
        return _log(x)
    return _log(x) / _log(base)


def nextafter(x, y, steps=None):
    if steps is None:
        return _math.nextafter(x, y)
    steps = _as_builtin_int(steps)
    _require_nonnegative(steps)
    result = x
    for _ in range(steps):
        result = _math.nextafter(result, y)
    return result


def factorial(n):
    n = _as_builtin_int(n)
    _require_nonnegative(n)
    result = 1
    for i in range(2, n + 1):
        result = result * i
    return result


def comb(n, k):
    n = _as_builtin_int(n)
    k = _as_builtin_int(k)
    _require_nonnegative(n)
    _require_nonnegative(k)
    if k > n:
        return 0
    other = n - k
    if other < k:
        k = other
    result = 1
    for i in range(1, k + 1):
        result = result * (n - k + i) // i
    return result


def perm(n, k=None):
    n = _as_builtin_int(n)
    if k is None:
        k = n
    else:
        k = _as_builtin_int(k)
    _require_nonnegative(n)
    _require_nonnegative(k)
    if k > n:
        return 0
    result = 1
    stop = n - k
    while n > stop:
        result = result * n
        n = n - 1
    return result


def gcd(*integers):
    result = 0
    for value in integers:
        value = _as_builtin_int(value)
        value = _abs(value)
        while value != 0:
            tmp = result % value
            result = value
            value = tmp
    return result


def lcm(*integers):
    result = 1
    for value in integers:
        value = _as_builtin_int(value)
        value = _abs(value)
        if result == 0 or value == 0:
            result = 0
        else:
            common = gcd(result, value)
            quotient = result // common
            result = quotient * value
    return result


def isqrt(n):
    n = _as_builtin_int(n)
    _require_nonnegative(n)
    if n < 2:
        return n
    low = 1
    high = n
    while low <= high:
        mid = (low + high) // 2
        square = mid * mid
        if square == n:
            return mid
        if square < n:
            low = mid + 1
        else:
            high = mid - 1
    return high


def prod(iterable, start=1):
    result = start
    for item in iterable:
        result = result * item
    return result


# The partials summation and compensated vector norm below are adapted from
# CPython v3.14.5, Modules/mathmodule.c (math_fsum and vector_norm).
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.
# They assume binary64 operations with round-to-nearest, ties-to-even.


def _as_real(value):
    # float() also accepts strings/bytes, unlike math's numeric conversion.
    # Custom __float__/__index__ dispatch is not supported by the VM yet.
    if not isinstance(value, int) and not isinstance(value, float):
        raise TypeError("must be a real number")
    return float(value)


def fsum(seq, /):
    partials = []
    special_sum = 0.0
    inf_sum = 0.0
    for item in seq:
        x = _as_real(item)
        saved = x
        remaining = []
        for y in partials:
            if _abs(x) < _abs(y):
                temporary = x
                x = y
                y = temporary
            hi = x + y
            yr = hi - x
            lo = y - yr
            if lo != 0.0:
                remaining.append(lo)
            x = hi
        partials = remaining
        if x != 0.0:
            if not isfinite(x):
                if isfinite(saved):
                    raise OverflowError("intermediate overflow in fsum")
                if isinf(saved):
                    inf_sum = inf_sum + saved
                special_sum = special_sum + saved
                partials = []
            else:
                partials.append(x)

    if special_sum != 0.0:
        if isnan(inf_sum):
            raise ValueError("-inf + inf in fsum")
        return special_sum

    hi = 0.0
    lo = 0.0
    if len(partials) > 0:
        hi = partials.pop()
        while len(partials) > 0:
            x = hi
            y = partials.pop()
            hi = x + y
            yr = hi - x
            lo = y - yr
            if lo != 0.0:
                break
        # Resolve a halfway result using the sign of the remaining tail.
        if len(partials) > 0:
            tail = partials[-1]
            if (lo < 0.0 and tail < 0.0) or (lo > 0.0 and tail > 0.0):
                y = lo * 2.0
                x = hi + y
                yr = x - hi
                if y == yr:
                    hi = x
    return hi


def _vector_norm(coordinates):
    maximum = 0.0
    found_nan = False
    for x in coordinates:
        if isnan(x):
            found_nan = True
        x = _abs(x)
        if x > maximum:
            maximum = x
    if isinf(maximum):
        return maximum
    if found_nan:
        return nan
    if maximum == 0.0 or len(coordinates) <= 1:
        return maximum

    exponent = frexp(maximum)[1]
    if exponent < -1023:
        # Scaling by 2**-exponent would overflow for tiny subnormals.
        normal_min = 2.2250738585072014e-308
        normalized = []
        for x in coordinates:
            normalized.append(x / normal_min)
        return normal_min * _vector_norm(normalized)

    scale = ldexp(1.0, -exponent)
    csum = 1.0
    frac1 = 0.0
    frac2 = 0.0
    for x in coordinates:
        x = x * scale
        product = x * x
        product_lo = fma(x, x, -product)
        total = csum + product
        total_lo = (csum - total) + product
        csum = total
        frac1 = frac1 + product_lo
        frac2 = frac2 + total_lo

    h = sqrt(csum - 1.0 + (frac1 + frac2))
    # Correct the rounded square root using the residual of its square.
    product = -h * h
    product_lo = fma(-h, h, -product)
    total = csum + product
    total_lo = (csum - total) + product
    csum = total
    frac1 = frac1 + product_lo
    frac2 = frac2 + total_lo
    residual = csum - 1.0 + (frac1 + frac2)
    h = h + residual / (2.0 * h)
    # True norm overflow returns infinity, rather than a libm range error.
    return h / scale


def hypot(*coordinates):
    converted = []
    for coordinate in coordinates:
        converted.append(_as_real(coordinate))
    return _vector_norm(converted)


def dist(p, q, /):
    # Materialize both iterables before checking dimensions or converting.
    # list(iterable) is supported; tuple(iterable) is not yet supported.
    p = list(p)
    q = list(q)
    if len(p) != len(q):
        raise ValueError("both points must have the same number of dimensions")
    differences = []
    for i in range(len(p)):
        px = _as_real(p[i])
        qx = _as_real(q[i])
        differences.append(px - qx)
    return _vector_norm(differences)


_SUMPROD_INT_LIMIT = 2**63
_SUMPROD_INT_MIN = -_SUMPROD_INT_LIMIT


# The float dot product is adapted from CPython's Modules/mathmodule.c at
# 666c0840dcac9941fa41ec619fef8d45cd849a0b.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.
def _two_sum(a, b, folded_prefix=False):
    """Split a binary64 sum into its rounded value and rounding error."""
    high = a + b
    b_part = high - a
    if folded_prefix and isinf(b_part) and isfinite(high):
        # The larger operand is b. Recover the error without subtracting a.
        return high, (b - high) + a
    return high, (a - (high - b_part)) + (b - b_part)


def _finish_dot(high, low, tail, folded_prefix):
    result = _two_sum(low, high, folded_prefix)
    if folded_prefix and isinf(result[0]) and isfinite(low) and isfinite(tail):
        # Both same-sign parts are integral when their sum overflows. Include
        # the tail exactly before rounding at the binary64 overflow boundary.
        ratio = tail.as_integer_ratio()
        denominator = ratio[1]
        try:
            return ((int(high) + int(low)) * denominator + ratio[0]) / denominator
        except OverflowError:
            return result[0]
    return tail + result[1] + result[0]


def sumprod(p, q):
    """Return the sum of products of two equally long iterables."""
    xs = iter(p)
    ys = iter(q)
    exhausted = []
    high = 0.0
    low = 0.0
    tail = 0.0
    total = 0
    compensated = True
    has_float_subtotal = False
    folded_prefix = False
    while True:
        left = next(xs, exhausted)
        right = next(ys, exhausted)

        if left is exhausted or right is exhausted:
            if left is not right:
                raise ValueError("Inputs are not the same length")
            if has_float_subtotal:
                return total + _finish_dot(high, low, tail, folded_prefix)
            return total

        product = left * right
        if compensated:
            left_type = _runtime_type(left)
            right_type = _runtime_type(right)
            if ((left_type is float
                 and (right_type is float or right_type is int or right_type is bool))
                    or (right_type is float and (left_type is int or left_type is bool))):
                pair = _two_sum(high, product, folded_prefix)
                if isfinite(pair[0]):
                    if not has_float_subtotal:
                        # Surface integer conversion overflow before reading another pair.
                        if total != 0:
                            prefix = float(total)
                            if total < _SUMPROD_INT_MIN or total >= _SUMPROD_INT_LIMIT:
                                # Include the wide prefix before rounding the float subtotal.
                                pair = _two_sum(prefix, product, True)
                                if not isfinite(pair[0]):
                                    total = pair[0]
                                    compensated = False
                                    continue
                                total = 0
                                folded_prefix = True
                            else:
                                total = prefix
                        has_float_subtotal = True
                    # Accumulate both product and addition rounding errors.
                    product_error = fma(left, right, -product)
                    lower = _two_sum(low, product_error)
                    carry = _two_sum(lower[0], pair[1])
                    high = pair[0]
                    low = carry[0]
                    tail = tail + lower[1] + carry[1]
                    continue
            elif (not has_float_subtotal
                  and left_type is int and right_type is int):
                total = total + product
                continue
            # Finish the finite prefix before switching to ordinary arithmetic.
            if has_float_subtotal:
                total = total + _finish_dot(high, low, tail, folded_prefix)
                has_float_subtotal = False
            compensated = False
        total = total + product
