# Adapted from pyperformance bm_spectral_norm 1.14.0,
# revision 2ab96f98f98274d07ebfdfd66e4f021723179706.
# See PYPerformance-LICENSE and BenchmarksGame-LICENSE.
# Contributed by Sebastien Loisel. Modified by Isaac Gouy, Josh Goldfoot,
# Simon Descarpentries and Jason Stitt.


def matrix_entry(i, j):
    return 1.0 / ((i + j) * (i + j + 1) // 2 + i + 1)


def multiply_vector(row_product, vector):
    result = []
    # Preserve the list copy in pyperformance's row loop setup.
    for i in range(len(list(vector))):
        result.append(row_product((i, vector)))
    return result


def multiply_ata(vector):
    return multiply_vector(
        transpose_row_product, multiply_vector(row_product, vector)
    )


def row_product(row_and_vector):
    i = row_and_vector[0]
    vector = row_and_vector[1]
    partial_sum = 0
    for entry in enumerate(vector):
        j = entry[0]
        partial_sum += matrix_entry(i, j) * entry[1]
    return partial_sum


def transpose_row_product(row_and_vector):
    i = row_and_vector[0]
    vector = row_and_vector[1]
    partial_sum = 0
    for entry in enumerate(vector):
        j = entry[0]
        partial_sum += matrix_entry(j, i) * entry[1]
    return partial_sum


def spectral_norm_sums(n):
    u = [1] * n
    for _ in range(10):
        v = multiply_ata(u)
        u = multiply_ata(v)

    v_b_v = 0
    vv = 0
    for entries in zip(u, v):
        u_entry = entries[0]
        v_entry = entries[1]
        v_b_v += u_entry * v_entry
        vv += v_entry * v_entry
    return v_b_v, vv


def run(n):
    sums = spectral_norm_sums(n)
    return int(sums[0] + sums[1])


# Check both reductions against the pinned pyperformance workload at N=130.
reference_sums = spectral_norm_sums(130)
assert abs(reference_sums[0] - 783450668.5017612) < 0.00001
assert abs(reference_sums[1] - 482526660.9208582) < 0.00001
