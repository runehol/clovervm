from itertools import count, islice


# Exercise the mixed path repeatedly without relying on multiplication for the
# counter implementation. These power-of-two increments are exactly representable.
values = list(islice(count(0.5, 2**60), 240))
assert values[0] == 0.5
assert values[-1] == 275548239601036427264.0
