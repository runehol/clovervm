# Exercise each supplied arity on the same sites before and after cache fill.
events = []


class Left:
    @staticmethod
    def __neg__():
        return 42

    @staticmethod
    def __getitem__(key, default=17):
        return key, default

    def __add__(self, other):
        events.append((self, other))
        return NotImplemented

    def __setitem__(self, *args, **kwargs):
        events.append((self, args, kwargs))


class Right:
    def __radd__(*args, **kwargs):
        return args, kwargs


class Field:
    def __get__(self, obj, owner, default=23):
        return self, obj, owner, default


class Getter:
    def __call__(self, obj):
        return self, obj


field = Field()
getter = Getter()


class Holder:
    x = field
    y = property(getter)


def check(left, right, obj):
    assert -left == 42
    assert left[None] == (None, 17)
    assert left + right == ((right, left), {})
    left[-7] = None
    assert events.pop() == (left, (-7, None), {})
    assert events.pop() == (left, right)
    assert obj.x == (field, obj, Holder, 23)
    assert Holder.x == (field, None, Holder, 23)
    assert obj.y == (getter, obj)


check(Left(), Right(), Holder())
check(Left(), Right(), Holder())
assert events == []
