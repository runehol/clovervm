# Adapted from Benchmarks Game 25.03, Python 3 #8 (January 2025).
# https://benchmarksgame-team.pages.debian.net/benchmarksgame/program/fannkuchredux-python3-8.html
# Isaac Gouy's transliteration of Rex Kerr's Scala program.
# See BenchmarksGame-LICENSE.


def fannkuch_redux(n):
    if n < 2:
        return 0, 0
    permutation = [0] * n
    for index in range(n):
        permutation[index] = index
    scratch = [0] * n
    rotations_left = [0] * n
    max_flips = 0
    permutation_index = 0
    checksum = 0
    width = n

    while True:
        while width != 1:
            rotations_left[width - 1] = width
            width -= 1
        index = 0
        while index < n:
            scratch[index] = permutation[index]
            index += 1

        flips = 0
        last = scratch[0]
        while last != 0:
            index = 0
            while 2 * index < last:
                item = scratch[index]
                scratch[index] = scratch[last - index]
                scratch[last - index] = item
                index += 1
            last = scratch[0]
            flips += 1

        if flips > max_flips:
            max_flips = flips
        if (permutation_index & 1) == 0:
            checksum += flips
        else:
            checksum -= flips

        # Rotate successively larger prefixes to get the next permutation.
        while True:
            if width == n:
                return checksum, max_flips
            first = permutation[0]
            index = 0
            while index < width:
                permutation[index] = permutation[index + 1]
                index += 1
            permutation[width] = first
            rotations_left[width] -= 1
            if rotations_left[width] > 0:
                break
            width += 1
        permutation_index += 1


def run(n):
    result = fannkuch_redux(n)
    # Pack the checksum and the flip count for the integer-result harness.
    return result[0] * 128 + result[1]


# Benchmarks Game reference output for N=7.
assert fannkuch_redux(7) == (228, 16)
