# Exact builtin floats have Python identity by binary64 bits.
class F(float):
    pass


a = float("1.25")
b = float("1.25")
assert a is b and a is 1.25
assert a + b is float("2.5")
assert float("inf") is float("inf")
assert a is not None and a is not [] and a is not True
assert a is not float("1.5")
positive = float("0")
negative = -positive
assert positive == negative and positive is not negative
assert negative in [positive] and {positive: 1}[negative] == 1

x = float("nan")
y = float("nan")
z = -x
assert x is y and not (x is not y)
assert x is not z and x != y and x != x
assert object.__eq__(x, y) is True
assert x in [y] and y in (x,) and z not in (x,)
assert [x] == [y] and (x,) == (y,) and [z] != [x]


class Iterable:
    def __iter__(self):
        return iter([x])


class Indexed:
    def __getitem__(self, index):
        if index == 0:
            return x
        raise IndexError


for container in (Iterable(), Indexed()):
    assert y in container and z not in container

d = {x: 1, y: 2, z: 3}
assert len(d) == 2 and d[x] == 2 and d[z] == 3
assert {1: x} == {1: y} and {(x,): 7}[(y,)] == 7
del d[y]
assert x not in d and z in d

p = F(a)
q = F(b)
assert p is p and p is not q and p is not a and p == q
assert float(p) is a
u = F(x)
v = F(y)
assert u is not v and u is not x and u not in [v]
assert len({x: 1, u: 2, v: 3}) == 3
