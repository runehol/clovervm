"""A CloverVM collections subset with UserDict, ChainMap, and deque.

Mapping ABCs, view set operations, and subclass-preserving UserDict copies
are deferred. See doc/stdlib-module-bringup-checklist.md for dependencies.
"""

# Portions adapted from CPython 3.14.5's Lib/collections/__init__.py and
# Lib/_collections_abc.py. Copyright (c) Python Software Foundation.
# Mapping mixins: Copyright 2007 Google, Inc. All Rights Reserved.
# Licensed to PSF under a Contributor Agreement.
# The derived portions are licensed under the PSF License Agreement.
# ChainMap and UserDict.fromkeys are adapted from Lib/collections/__init__.py
# in CPython 3.14.10.

from builtins import __clover_runtime_type__ as _runtime_type


_sentinel = object()


def _pair(element):
    # The VM does not yet implement unpacking assignment. Consume exactly two
    # items, preserving the mapping mixin's TypeError/ValueError distinction.
    iterator = iter(element)
    try:
        key = next(iterator)
        value = next(iterator)
    except StopIteration:
        raise ValueError("not enough values to unpack (expected 2)")
    try:
        next(iterator)
    except StopIteration:
        return key, value
    raise ValueError("too many values to unpack (expected 2)")


class _MappingView:
    def __init__(self, mapping):
        self._mapping = mapping

    def __len__(self):
        return len(self._mapping)


class _KeysIterator:
    def __init__(self, mapping):
        self._mapping = mapping
        self._keys = iter(mapping)
        self._closed = False
        self._running = False

    def __iter__(self):
        return self

    def __next__(self):
        if self._closed:
            raise StopIteration
        if self._running:
            raise ValueError("generator already executing")
        self._running = True
        try:
            result = next(self._keys)
        except StopIteration:
            self._closed = True
            raise StopIteration
        except BaseException:
            self._closed = True
            raise
        finally:
            self._running = False
            if self._closed:
                self._mapping = None
                self._keys = None
        return result


class _KeysView(_MappingView):
    def __iter__(self):
        return _KeysIterator(self._mapping)

    def __contains__(self, key):
        return key in self._mapping

    def __repr__(self):
        return "KeysView(" + repr(self._mapping) + ")"


class _ValuesIterator:
    def __init__(self, mapping):
        self._mapping = mapping
        self._keys = iter(mapping)
        self._closed = False
        self._running = False

    def __iter__(self):
        return self

    def __next__(self):
        if self._closed:
            raise StopIteration
        if self._running:
            raise ValueError("generator already executing")
        self._running = True
        looking_up = False
        try:
            key = next(self._keys)
            looking_up = True
            result = self._mapping[key]
        except StopIteration:
            self._closed = True
            if looking_up:
                raise RuntimeError("generator raised StopIteration")
            raise StopIteration
        except BaseException:
            self._closed = True
            raise
        finally:
            self._running = False
            if self._closed:
                self._mapping = None
                self._keys = None
        return result


class _ValuesView(_MappingView):
    def __iter__(self):
        return _ValuesIterator(self._mapping)

    def __contains__(self, value):
        for key in self._mapping:
            item = self._mapping[key]
            if item is value or item == value:
                return True
        return False

    def __repr__(self):
        return "ValuesView(" + repr(self._mapping) + ")"


class _ItemsIterator:
    def __init__(self, mapping):
        self._mapping = mapping
        self._keys = iter(mapping)
        self._closed = False
        self._running = False

    def __iter__(self):
        return self

    def __next__(self):
        if self._closed:
            raise StopIteration
        if self._running:
            raise ValueError("generator already executing")
        self._running = True
        looking_up = False
        try:
            key = next(self._keys)
            looking_up = True
            result = (key, self._mapping[key])
        except StopIteration:
            self._closed = True
            if looking_up:
                raise RuntimeError("generator raised StopIteration")
            raise StopIteration
        except BaseException:
            self._closed = True
            raise
        finally:
            self._running = False
            if self._closed:
                self._mapping = None
                self._keys = None
        return result


class _ItemsView(_MappingView):
    def __iter__(self):
        return _ItemsIterator(self._mapping)

    def __contains__(self, item):
        pair = _pair(item)
        try:
            value = self._mapping[pair[0]]
        except KeyError:
            return False
        return value is pair[1] or value == pair[1]

    def __repr__(self):
        return "ItemsView(" + repr(self._mapping) + ")"


class UserDict:
    """A mutable mapping with a public backing dictionary, data."""

    __hash__ = None

    def __init__(self, dict=None, /, **kwargs):
        self.data = {}
        if dict is not None:
            self.update(dict)
        if kwargs:
            self.update(kwargs)

    def __len__(self):
        return len(self.data)

    def __getitem__(self, key):
        if key in self.data:
            return self.data[key]
        if hasattr(self.__class__, "__missing__"):
            return self.__class__.__missing__(self, key)
        raise KeyError(key)

    def __setitem__(self, key, item):
        self.data[key] = item

    def __delitem__(self, key):
        del self.data[key]

    def __contains__(self, key):
        return key in self.data

    def __iter__(self):
        return iter(self.data)

    def __repr__(self):
        return repr(self.data)

    def __eq__(self, other):
        if not isinstance(other, (UserDict, dict)):
            return NotImplemented
        return dict(self.items()) == dict(other.items())

    def __ne__(self, other):
        result = self.__class__.__eq__(self, other)
        if result is NotImplemented:
            return NotImplemented
        return not result

    def get(self, key, default=None):
        if key in self:
            return self[key]
        return default

    def keys(self):
        return _KeysView(self)

    def values(self):
        return _ValuesView(self)

    def items(self):
        return _ItemsView(self)

    def update(self, other=(), /, **kwds):
        if isinstance(other, (UserDict, dict)):
            for key in other:
                self[key] = other[key]
        elif hasattr(other, "keys"):
            for key in other.keys():
                self[key] = other[key]
        else:
            for element in other:
                pair = _pair(element)
                self[pair[0]] = pair[1]
        for key in kwds.keys():
            self[key] = kwds[key]

    def setdefault(self, key, default=None):
        try:
            return self[key]
        except KeyError:
            self[key] = default
        return default

    def pop(self, key, default=_sentinel):
        try:
            value = self[key]
        except KeyError:
            if default is _sentinel:
                raise
            return default
        del self[key]
        return value

    def popitem(self):
        try:
            key = next(iter(self))
        except StopIteration:
            raise KeyError
        value = self[key]
        del self[key]
        return key, value

    def clear(self):
        try:
            while True:
                self.popitem()
        except KeyError:
            pass

    def copy(self):
        if self.__class__ is not UserDict:
            raise NotImplementedError("UserDict subclass copies require copy support")
        return UserDict(self.data.copy())

    @classmethod
    def fromkeys(cls, iterable, value=None):
        result = cls()
        for key in iterable:
            result[key] = value
        return result


def _chainmap_keys(maps, *, allow_early_stop=False):
    keys = {}
    for mapping in maps:
        received_key = False
        try:
            for key in mapping:
                received_key = True
                keys[key] = None
        except StopIteration:
            # CPython's map(dict.fromkeys, ...) stops the iteration snapshot
            # if acquiring a mapping's iterator raises StopIteration.
            if allow_early_stop and not received_key:
                break
            raise
    return keys


class ChainMap:
    """A layered mapping with writes and deletions confined to its first map."""

    __hash__ = None

    def __init__(self, *maps):
        self.maps = list(maps) or [{}]

    def __missing__(self, key):
        raise KeyError(key)

    def __getitem__(self, key):
        for mapping in self.maps:
            try:
                return mapping[key]
            except KeyError:
                pass
        return self.__missing__(key)

    def __setitem__(self, key, value):
        self.maps[0][key] = value

    def __delitem__(self, key):
        try:
            del self.maps[0][key]
        except KeyError:
            raise KeyError("Key not found in the first mapping: " + repr(key))

    def __contains__(self, key):
        for mapping in self.maps:
            if key in mapping:
                return True
        return False

    def get(self, key, default=None):
        if key in self:
            return self[key]
        return default

    def __bool__(self):
        for mapping in self.maps:
            if mapping:
                return True
        return False

    def __len__(self):
        return len(_chainmap_keys(list(self.maps)))

    def __iter__(self):
        # Earlier mappings shadow values without moving keys from later maps.
        return iter(_chainmap_keys(self.maps[::-1], allow_early_stop=True))

    def keys(self):
        return _KeysView(self)

    def items(self):
        return _ItemsView(self)

    def values(self):
        return _ValuesView(self)

    def copy(self):
        """Copy the first mapping and share the remaining mappings."""
        return self.__class__(self.maps[0].copy(), *self.maps[1:])

    __copy__ = copy

    def new_child(self, m=None, **kwargs):
        if m is None:
            m = kwargs
        elif kwargs:
            m.update(kwargs)
        return self.__class__(m, *self.maps)

    def _get_parents(self):
        return self.__class__(*self.maps[1:])

    parents = property(_get_parents)


def _deque_index_bound(value):
    if not isinstance(value, int):
        value = __clover_call_special__(
            value, "__index__", TypeError,
            "slice indices must be integers or have an __index__ method",
        )
        if not isinstance(value, int):
            raise TypeError("__index__ returned non-int")
    return int.__index__(value)


def _deque_clip_bound(bound, size):
    if bound < 0:
        bound += size
        if bound < 0:
            return 0
    elif bound > size:
        return size
    return bound


class deque:
    """A double-ended queue with an optional length limit."""

    __hash__ = None

    def __init__(self, /, iterable=_sentinel, maxlen=None):
        if maxlen is not None:
            if not isinstance(maxlen, int):
                raise TypeError("an integer is required")
            maxlen = int.__index__(maxlen)
            # Current CloverVM targets have 64-bit platform sizes. sys.maxsize
            # is the narrower SMI limit.
            if maxlen < -(2**63) or maxlen >= 2**63:
                raise OverflowError("Python int too large to convert to C ssize_t")
            if maxlen < 0:
                raise ValueError("maxlen must be non-negative")

        self._deque_maxlen = maxlen
        size = getattr(self, "_deque_size", None)
        if size is None:
            self._deque_slots = []
            self._deque_head = 0
            self._deque_size = 0
            self._deque_version = 0
        elif size:
            # Release the old contents after publishing the empty state.
            old_slots = self._deque_slots
            self._deque_slots = []
            self._deque_head = 0
            self._deque_size = 0
            self._deque_version += 1
            old_slots = None
        if iterable is not _sentinel:
            _deque_type._extend(self, iterable, left=False)

    def _get_maxlen(self):
        return self._deque_maxlen

    maxlen = property(_get_maxlen)

    def __len__(self):
        return self._deque_size

    def __iter__(self):
        return _DequeIterator(self)

    def append(self, item, /):
        _deque_type._push(self, item, self._deque_maxlen, left=False)

    def appendleft(self, item, /):
        _deque_type._push(self, item, self._deque_maxlen, left=True)

    def pop(self, /):
        return _deque_type._pop(self, left=False)

    def popleft(self, /):
        return _deque_type._pop(self, left=True)

    def extend(self, iterable, /):
        _deque_type._extend(self, iterable, left=False)

    def extendleft(self, iterable, /):
        _deque_type._extend(self, iterable, left=True)

    def count(self, value, /):
        """Return the number of occurrences of value."""
        if not isinstance(self, _deque_type):
            raise TypeError("count requires a deque instance")
        slots = self._deque_slots
        head = self._deque_head
        capacity = len(slots)
        version = self._deque_version
        matches = 0
        for offset in range(self._deque_size):
            item = slots[(head + offset) % capacity]
            if item is value or item == value:
                matches += 1
            if version != self._deque_version:
                raise RuntimeError("deque mutated during iteration")
        return matches

    def index(self, value, start=0, stop=2**63 - 1, /):
        """Return the first index of value between start and stop."""
        if not isinstance(self, _deque_type):
            raise TypeError("index requires a deque instance")
        start = _deque_index_bound(start)
        stop = _deque_index_bound(stop)
        # Bound callbacks can change both the length and the ring.
        size = self._deque_size
        start = _deque_clip_bound(start, size)
        stop = _deque_clip_bound(stop, size)
        slots = self._deque_slots
        head = self._deque_head
        capacity = len(slots)
        version = self._deque_version
        for offset in range(start, stop):
            item = slots[(head + offset) % capacity]
            # A match takes precedence over mutation for index.
            if item is value or item == value:
                return offset
            if version != self._deque_version:
                raise RuntimeError("deque mutated during iteration")
        raise ValueError("deque.index(x): x not in deque")

    def clear(self, /):
        """Remove all elements from the deque."""
        if self._deque_size == 0:
            return
        # Release the old contents after publishing the empty state.
        old_slots = self._deque_slots
        self._deque_slots = []
        self._deque_head = 0
        self._deque_size = 0
        self._deque_version += 1
        old_slots = None

    def reverse(self, /):
        """Reverse the deque in place."""
        size = self._deque_size
        if size < 2:
            return
        slots = self._deque_slots
        head = self._deque_head
        capacity = len(slots)
        # Keep the version unchanged so active iterators resume at their offset.
        for offset in range(size // 2):
            left = (head + offset) % capacity
            right = (head + size - 1 - offset) % capacity
            item = slots[left]
            slots[left] = slots[right]
            slots[right] = item

    def rotate(self, n=1, /):
        """Rotate right by n steps, or left if n is negative."""
        if not isinstance(n, int):
            raise TypeError("an integer is required")
        n = int.__index__(n)
        if n < -(2**63) or n >= 2**63:
            raise OverflowError("Python int too large to convert to C ssize_t")

        size = self._deque_size
        if size < 2:
            return
        # CPython invalidates iterators even for a zero shift.
        self._deque_version += 1
        shift = n % size
        if shift == 0:
            return
        if shift > size // 2:
            shift -= size

        slots = self._deque_slots
        capacity = len(slots)
        head = self._deque_head
        if size == capacity:
            self._deque_head = (head - shift) % capacity
            return

        if shift > 0:
            for _ in range(shift):
                tail = (head + size - 1) % capacity
                head = (head - 1) % capacity
                slots[head] = slots[tail]
                slots[tail] = None
        else:
            for _ in range(-shift):
                end = (head + size) % capacity
                slots[end] = slots[head]
                slots[head] = None
                head = (head + 1) % capacity
        self._deque_head = head

    def copy(self, /):
        """Return a shallow copy of the deque."""
        cls = _runtime_type(self)
        maxlen = self._deque_maxlen
        if cls is _deque_type:
            return _deque_type(_DequeIterator(self), maxlen)

        if maxlen is None:
            result = cls(self)
        else:
            result = cls(self, maxlen)
        result_type = _runtime_type(result)
        if not issubclass(result_type, _deque_type):
            raise TypeError(
                cls.__name__ + "() must return a deque, not " + result_type.__name__
            )
        return result

    def _grow(self):
        # Copy live entries in logical order before replacing the ring.
        slots = self._deque_slots
        capacity = len(slots)
        head = self._deque_head
        new_slots = []
        for offset in range(self._deque_size):
            new_slots.append(slots[(head + offset) % capacity])
        new_capacity = 2 * capacity if capacity else 4
        for offset in range(self._deque_size, new_capacity):
            new_slots.append(None)
        self._deque_slots = new_slots
        self._deque_head = 0

    def _push(self, item, limit, *, left):
        size = self._deque_size
        if limit == 0 and size == 0:
            self._deque_version += 1
            return
        if size == len(self._deque_slots):
            _deque_type._grow(self)
        slots = self._deque_slots
        capacity = len(slots)
        if left:
            index = (self._deque_head - 1) % capacity
            slots[index] = item
            self._deque_head = index
        else:
            slots[(self._deque_head + size) % capacity] = item
        self._deque_size = size + 1
        if limit is not None and self._deque_size > limit:
            # Trimming publishes the same single iterator invalidation as push.
            _deque_type._pop(self, left=not left)
        else:
            self._deque_version += 1

    def _pop(self, *, left):
        size = self._deque_size
        if size == 0:
            raise IndexError("pop from an empty deque")
        slots = self._deque_slots
        head = self._deque_head
        capacity = len(slots)
        index = head if left else (head + size - 1) % capacity
        item = slots[index]
        if left:
            self._deque_head = (head + 1) % capacity
        self._deque_size = size - 1
        self._deque_version += 1
        slots[index] = None
        return item

    def _extend(self, iterable, *, left):
        # Iterator callbacks can reinitialize this deque. Each extension uses
        # the limit captured before acquiring its source iterator.
        limit = self._deque_maxlen
        if iterable is self:
            iterable = list(iterable)
            limit = self._deque_maxlen
        iterator = iter(iterable)
        while True:
            try:
                item = next(iterator)
            except StopIteration:
                return
            if limit != 0:
                _deque_type._push(self, item, limit, left=left)
            item = None


# Keep internal method calls independent of the public export.
_deque_type = deque


class _DequeIterator:
    def __init__(self, source):
        self._source = source
        self._version = source._deque_version
        self._offset = 0

    def __iter__(self):
        return self

    def __next__(self):
        source = self._source
        if self._version != source._deque_version:
            raise RuntimeError("deque mutated during iteration")
        offset = self._offset
        if offset == source._deque_size:
            raise StopIteration
        slots = source._deque_slots
        item = slots[(source._deque_head + offset) % len(slots)]
        self._offset = offset + 1
        return item


__all__ = ["UserDict", "ChainMap", "deque"]
