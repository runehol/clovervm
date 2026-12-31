def abs(obj):
    """Return the absolute value of the argument."""
    return __clover_call_special__(
        obj, "__abs__", TypeError, "bad operand type for abs()"
    )


def iter(obj):
    """iter(iterable) -> iterator
iter(callable, sentinel) -> iterator

Get an iterator from an object.  In the first form, the argument must
supply its own iterator, or be a sequence.
In the second form, the callable is called until it returns the sentinel."""
    return __clover_call_special__(
        obj, "__iter__", TypeError, "object is not iterable"
    )


def next(obj, *default):
    """next(iterator[, default])

Return the next item from the iterator. If default is given and the iterator
is exhausted, it is returned instead of raising StopIteration."""
    if len(default) > 1:
        raise TypeError
    try:
        return __clover_call_special__(
            obj, "__next__", TypeError, "object is not an iterator"
        )
    except StopIteration:
        if len(default) == 0:
            raise
        return default[0]


def repr(obj):
    """Return the canonical string representation of the object.

For many object types, including most builtins, eval(repr(obj)) == obj."""
    return __clover_call_special__(
        obj, "__repr__", TypeError, "object has no __repr__"
    )


def hash(obj):
    """Return the hash value for the object."""
    return __clover_canonicalize_hash__(
        __clover_call_special__(
            obj, "__hash__", TypeError, "object is unhashable"
        )
    )


def len(obj):
    """Return the number of items in a container."""
    return _clover_builtin_validate_length(
        __clover_call_special__(
            obj, "__len__", TypeError, "object has no len()"
        )
    )


def getattr(obj, name, *default):
    """Return the named attribute from an object.

If a default is given, it is returned when the attribute is missing."""
    if not default:
        return _clover_builtin_read_attr(obj, name)
    if len(default) > 1:
        raise TypeError
    try:
        return _clover_builtin_read_attr(obj, name)
    except AttributeError:
        return default[0]


def hasattr(obj, name):
    """Return whether the object has the named attribute."""
    try:
        _clover_builtin_read_attr(obj, name)
    except AttributeError:
        return False
    return True


def vars(*obj):
    """Return __dict__ for an object, or locals() with no argument."""
    if len(obj) == 0:
        return locals()
    if len(obj) > 1:
        raise TypeError
    return _clover_builtin_getattr(obj[0], "__dict__")


def dir(*obj):
    """Return an alphabetized list of names in the local scope or on an object."""
    if len(obj) == 0:
        return _clover_builtin_dir(locals())
    if len(obj) > 1:
        raise TypeError
    return _clover_builtin_dir(obj[0])


def globals():
    """Return the dictionary containing the current scope's global variables."""
    return __clover_globals__()


def locals():
    """Return a dictionary containing the current scope's local variables."""
    return __clover_locals__()


def _clover_print_text(value):
    text = __clover_call_special__(
        value, "__str__", TypeError, "object has no __str__"
    )
    if not isinstance(text, str):
        raise TypeError("__str__ returned non-str")
    return text


def print(*args, sep=" ", end="\n", file=None, flush=False):
    """print(*args, sep=' ', end='\\n', file=None, flush=False)

Print the values to a stream, or to sys.stdout by default."""
    flush = True if flush else False
    if file is None:
        try:
            file = sys.stdout
        except AttributeError:
            pass
        else:
            if file is None:
                return None
        if file is None:
            # A missing slot is an error without a lookup exception as context.
            raise RuntimeError("lost sys.stdout")
    if sep is None:
        sep = " "
    elif not isinstance(sep, str):
        raise TypeError("sep must be None or a string")
    if end is None:
        end = "\n"
    elif not isinstance(end, str):
        raise TypeError("end must be None or a string")
    # Look up each writer before conversion, which may change file.write.
    first = True
    for obj in args:
        if first:
            first = False
        else:
            file.write(_clover_print_text(sep))
        file.write(_clover_print_text(obj))
    file.write(_clover_print_text(end))
    if flush:
        file.flush()


def _clover_flush_current_output_streams():
    previous = None
    for name in ("stdout", "stderr"):
        try:
            stream = getattr(sys, name)
            if stream is previous:
                continue
            previous = stream
            stream.flush()
        except BaseException:
            pass


def pow(a, b, modulo=None):
    """Return a raised to the power b, optionally reduced modulo modulo."""
    if modulo is None:
        return a**b
    return __clover_ternary_pow__(a, b, modulo)


def sum(iterable, start=0):
    """Return the sum of a 'start' value (default: 0) plus an iterable of numbers.

When the iterable is empty, return the start value.
This function is intended specifically for use with numeric values and may
reject non-numeric types."""
    total = start
    for item in iterable:
        total = total + item
    return total


def any(iterable):
    """Return True if bool(x) is True for any x in the iterable.

If the iterable is empty, return False."""
    for item in iterable:
        if item:
            return True
    return False


def all(iterable):
    """Return True if bool(x) is True for all values x in the iterable.

If the iterable is empty, return True."""
    for item in iterable:
        if not item:
            return False
    return True


def _clover_dict_next(iterator):
    return __clover_call_special__(
        iterator, "__next__", TypeError, "object is not an iterator"
    )


def _clover_dict_update(self, *args, **kwargs):
    if not isinstance(self, dict):
        raise TypeError
    if len(args) > 1:
        raise TypeError
    if len(args) == 1:
        source = args[0]
        if hasattr(source, "keys"):
            for key in source.keys():
                dict.__setitem__(self, key, source[key])
        else:
            for element in source:
                element_iterator = iter(element)
                try:
                    key = _clover_dict_next(element_iterator)
                    value = _clover_dict_next(element_iterator)
                except StopIteration:
                    raise ValueError
                try:
                    _clover_dict_next(element_iterator)
                except StopIteration:
                    dict.__setitem__(self, key, value)
                else:
                    raise ValueError
    for key in kwargs.keys():
        dict.__setitem__(self, key, kwargs[key])


def _clover_dict_new(cls, *args, **kwargs):
    if len(args) > 1:
        raise TypeError
    # Preserve the existing exact-dict keyword-only allocation fast path.
    if cls is dict and len(args) == 0:
        return kwargs
    result = _clover_dict_allocate(cls)
    if len(args) == 1:
        _clover_dict_update(result, args[0])
    _clover_dict_update(result, kwargs)
    return result


def _clover_iter_membership_fallback(container, needle):
    for item in container:
        if item is needle or item == needle:
            return True
    return False


def _clover_acquired_iterator_membership(iterator, needle):
    while True:
        try:
            item = __clover_call_special__(
                iterator, "__next__", TypeError, "object is not an iterator"
            )
        except StopIteration:
            return False
        if item is needle or item == needle:
            return True


def _clover_sequence_membership_fallback(container, needle):
    idx = 0
    while True:
        try:
            item = container[idx]
        except IndexError:
            return False
        except StopIteration:
            return False
        if item is needle or item == needle:
            return True
        idx += 1


def sorted(*args, **kwargs):
    """Return a new, stably sorted list from the iterable.

sorted(iterable, /, *, key=None, reverse=False)"""
    if len(args) != 1:
        raise TypeError("sorted expected 1 argument, got " + str(len(args)))
    # Like CPython, consume the source before list.sort validates keywords.
    result = _clover_iterable_to_exact_list(args[0])
    options = _clover_selection_keywords(kwargs, "sort", "reverse", False)
    _clover_list_sort(result, key=options[0], reverse=options[1])
    return result


def min(*args, **kwargs):
    """Return the smallest item, retaining the first item on ties.

min(iterable, /, *, key=None, default=...) or min(arg1, arg2, /, *args, key=None)"""
    return _clover_min_max(args, kwargs, False)


def max(*args, **kwargs):
    """Return the largest item, retaining the first item on ties.

max(iterable, /, *, key=None, default=...) or max(arg1, arg2, /, *args, key=None)"""
    return _clover_min_max(args, kwargs, True)


def _clover_selection_keywords(kwargs, name, second_name, second_default):
    # Match option names by their string payloads.
    # Read stored entries without invoking keyword hash/equality hooks again.
    if len(kwargs) > 2:
        raise TypeError(
            name + "() takes at most 2 keyword arguments (" + str(len(kwargs)) + " given)"
        )
    key = None
    has_key = False
    second = second_default
    has_second = False
    invalid = False
    entries = kwargs.items()
    for entry in entries:
        keyword = str.__str__(entry[0])
        if keyword == "key" and not has_key:
            key = entry[1]
            has_key = True
        elif keyword == second_name and not has_second:
            second = entry[1]
            has_second = True
        else:
            invalid = True
    if invalid:
        # CPython's error path uses rich comparison and str() for diagnostics.
        # Those hooks may raise, but cannot make an unrecognized name valid.
        for entry in entries:
            keyword = entry[0]
            if keyword not in ("key", second_name):
                diagnostic = str.__str__(str(keyword))
                raise TypeError(
                    name + "() got an unexpected keyword argument '" + diagnostic + "'"
                )
        raise TypeError("invalid keyword argument for " + name + "()")
    return (key, second, has_second)


def _clover_min_max(args, kwargs, want_max):
    name = "max" if want_max else "min"
    count = len(args)
    if count == 0:
        raise TypeError(name + " expected at least 1 argument, got 0")
    options = _clover_selection_keywords(kwargs, name, "default", None)
    key = options[0]
    default = options[1]
    has_default = options[2]
    if count > 1 and has_default:
        raise TypeError(
            "Cannot specify a default for " + name + "() with multiple positional arguments"
        )
    iterable = args[0] if count == 1 else args
    first = True
    for item in iterable:
        item_key = item if key is None else key(item)
        if first:
            best = item
            best_key = item_key
            first = False
        elif (item_key > best_key) if want_max else (item_key < best_key):
            best = item
            best_key = item_key
    if first:
        if has_default:
            return default
        raise ValueError(name + "() iterable argument is empty")
    return best


def _clover_list_init(self, iterable=(), /):
    list.clear(self)
    for item in iterable:
        list.append(self, item)


def _clover_list_sort_items(items, key, reverse):
    # This helper is entered once with an exact List holding detached storage.
    # Keep key calls, comparisons, truth conversion, and merge loops in Python.
    count = len(items)
    sort_keys = items
    if key is not None:
        sort_keys = []
        for item in items:
            sort_keys.append(key(item))
    if count < 2:
        return None

    order = []
    index = 0
    while index < count:
        order.append(index)
        index += 1
    if reverse:
        order.reverse()
    scratch = order.copy()
    width = 1
    while width < count:
        begin = 0
        while begin < count:
            middle = begin + width
            if middle > count:
                middle = count
            end = begin + 2 * width
            if end > count:
                end = count
            left = begin
            right = middle
            output = begin
            while left < middle and right < end:
                if sort_keys[order[right]] < sort_keys[order[left]]:
                    scratch[output] = order[right]
                    right += 1
                else:
                    scratch[output] = order[left]
                    left += 1
                output += 1
            while left < middle:
                scratch[output] = order[left]
                output += 1
                left += 1
            while right < end:
                scratch[output] = order[right]
                output += 1
                right += 1
            begin = end
        previous = order
        order = scratch
        scratch = previous
        width *= 2
    if reverse:
        order.reverse()

    # No Python callbacks run while applying the permutation to the exact List.
    # The original order is untouched until every comparison has succeeded.
    index = 0
    while index < count:
        if order[index] != index:
            saved = items[index]
            destination = index
            while order[destination] != index:
                source = order[destination]
                items[destination] = items[source]
                order[destination] = destination
                destination = source
            items[destination] = saved
            order[destination] = destination
        index += 1
    return None


def _clover_list_sort(self, /, *, key=None, reverse=False):
    """Sort the list in place, stably, and return None."""
    if not isinstance(self, list):
        raise TypeError("list.sort expects a list receiver")
    reverse = True if reverse else False
    return _clover_list_sort_impl(self, key, _clover_list_sort_items, reverse)


def _clover_list_eq(self, other, /):
    if not isinstance(self, list):
        raise TypeError("list.__eq__ expects a list receiver")
    if not isinstance(other, list):
        return NotImplemented
    if list.__len__(self) != list.__len__(other):
        return False
    i = 0
    while i < list.__len__(self) and i < list.__len__(other):
        a = list.__getitem__(self, i)
        b = list.__getitem__(other, i)
        if a is not b:
            if not (a == b):
                break
        i += 1
    # A callback can exhaust either list even when its comparison was false.
    if i >= list.__len__(self) or i >= list.__len__(other):
        return list.__len__(self) == list.__len__(other)
    return False


# Inherited __ne__ compares list payloads, not a subclass's __eq__ override.
def _clover_list_ne(self, other, /):
    if not isinstance(self, list):
        raise TypeError("list.__ne__ expects a list receiver")
    result = _clover_list_eq(self, other)
    if result is NotImplemented:
        return result
    return not result


def _clover_list_count(self, needle, /):
    """Return number of occurrences of value."""
    if not isinstance(self, list):
        raise TypeError
    count = 0
    i = 0
    while i < list.__len__(self):
        item = list.__getitem__(self, i)
        if item is needle or item == needle:
            count += 1
        i += 1
    return count


def _clover_list_index(self, needle, start=0, stop=sys.maxsize, /):
    if not isinstance(self, list):
        raise TypeError
    if (
        not isinstance(start, int)
        or not isinstance(stop, int)
    ):
        raise TypeError
    size = list.__len__(self)
    if start < 0:
        start += size
        if start < 0:
            start = 0
    if stop < 0:
        stop += size
        if stop < 0:
            stop = 0
    i = start
    while i < stop and i < list.__len__(self):
        item = list.__getitem__(self, i)
        if item is needle or item == needle:
            return int(i)
        i += 1
    raise ValueError


def _clover_tuple_eq(self, other, /):
    if not isinstance(self, tuple):
        raise TypeError("tuple.__eq__ expects a tuple receiver")
    if not isinstance(other, tuple):
        return NotImplemented
    left_size = tuple.__len__(self)
    right_size = tuple.__len__(other)
    i = 0
    while i < left_size and i < right_size:
        a = tuple.__getitem__(self, i)
        b = tuple.__getitem__(other, i)
        if a is not b:
            if not (a == b):
                return False
        i += 1
    return left_size == right_size


# Inherited __ne__ compares tuple payloads, not a subclass's __eq__ override.
def _clover_tuple_ne(self, other, /):
    if not isinstance(self, tuple):
        raise TypeError("tuple.__ne__ expects a tuple receiver")
    result = _clover_tuple_eq(self, other)
    if result is NotImplemented:
        return result
    return not result


# Slice fields are immutable; tuple comparison owns callback and truth semantics.
def _clover_slice_eq(self, other, /):
    if not isinstance(self, slice):
        raise TypeError("slice.__eq__ expects a slice receiver")
    if not isinstance(other, slice):
        return NotImplemented
    if self is other:
        return True
    return (self.start, self.stop, self.step) == (other.start, other.stop, other.step)


def _clover_slice_ne(self, other, /):
    if not isinstance(self, slice):
        raise TypeError("slice.__ne__ expects a slice receiver")
    result = _clover_slice_eq(self, other)
    if result is NotImplemented:
        return result
    return not result


def _clover_slice_lt(self, other, /):
    if not isinstance(self, slice):
        raise TypeError("slice.__lt__ expects a slice receiver")
    if not isinstance(other, slice):
        return NotImplemented
    if self is other:
        return False
    return (self.start, self.stop, self.step) < (other.start, other.stop, other.step)


def _clover_slice_le(self, other, /):
    if not isinstance(self, slice):
        raise TypeError("slice.__le__ expects a slice receiver")
    if not isinstance(other, slice):
        return NotImplemented
    if self is other:
        return True
    return (self.start, self.stop, self.step) <= (other.start, other.stop, other.step)


def _clover_slice_gt(self, other, /):
    if not isinstance(self, slice):
        raise TypeError("slice.__gt__ expects a slice receiver")
    if not isinstance(other, slice):
        return NotImplemented
    if self is other:
        return False
    return (self.start, self.stop, self.step) > (other.start, other.stop, other.step)


def _clover_slice_ge(self, other, /):
    if not isinstance(self, slice):
        raise TypeError("slice.__ge__ expects a slice receiver")
    if not isinstance(other, slice):
        return NotImplemented
    if self is other:
        return True
    return (self.start, self.stop, self.step) >= (other.start, other.stop, other.step)


def _clover_tuple_count(self, needle, /):
    """Return number of occurrences of value."""
    if not isinstance(self, tuple):
        raise TypeError
    size = tuple.__len__(self)
    count = 0
    i = 0
    while i < size:
        item = tuple.__getitem__(self, i)
        if item is needle or item == needle:
            count += 1
        i += 1
    return count


def _clover_tuple_index(self, needle, start=0, stop=sys.maxsize, /):
    if not isinstance(self, tuple):
        raise TypeError
    if (
        not isinstance(start, int)
        or not isinstance(stop, int)
    ):
        raise TypeError
    size = tuple.__len__(self)
    if start < 0:
        start += size
        if start < 0:
            start = 0
    if stop < 0:
        stop += size
        if stop < 0:
            stop = 0
    i = start
    while i < stop and i < size:
        item = tuple.__getitem__(self, i)
        if item is needle or item == needle:
            return int(i)
        i += 1
    raise ValueError


def _clover_list_remove(self, needle, /):
    """Remove first occurrence of value."""
    if not isinstance(self, list):
        raise TypeError
    i = 0
    while i < list.__len__(self):
        item = list.__getitem__(self, i)
        if item is needle or item == needle:
            # Equality can remove this slot. CPython still reports success.
            if i < list.__len__(self):
                list.__delitem__(self, i)
            return None
        i += 1
    raise ValueError


def _clover_iterable_to_exact_tuple(source):
    builder = []
    for item in source:
        __clover_list_append__(builder, item)
    return __clover_list_to_tuple__(builder)


def _clover_iterable_to_exact_list(source):
    builder = []
    for item in source:
        __clover_list_append__(builder, item)
    return builder


def _clover_merge_call_keyword_mapping(callable, destination, source):
    try:
        keys = source.keys()
    except AttributeError:
        _clover_raise_call_mapping_error(callable, source)
    keys = __clover_to_exact_list__(keys)
    for key in keys:
        name = str.__str__(key) if isinstance(key, str) else key
        if name in destination:
            _clover_raise_duplicate_keyword(callable, name)
        destination[name] = source[key]
    return None


def _clover_list_extend(builder, source):
    for item in source:
        __clover_list_append__(builder, item)
    return None


def _clover_method_call(self, /, *args, **kwargs):
    if not isinstance(self, __clover_method_type__):
        raise TypeError("method.__call__ expects a method receiver")
    return self.__func__(self.__self__, *args, **kwargs)


def _clover_method_eq(self, other, /):
    if not isinstance(self, __clover_method_type__):
        raise TypeError("method.__eq__ expects a method receiver")
    if not isinstance(other, __clover_method_type__):
        return NotImplemented
    target = self.__func__
    other_target = other.__func__
    if target is not other_target and not (target == other_target):
        return False
    return self.__self__ is other.__self__


def _clover_staticmethod_call(self, /, *args, **kwargs):
    if not isinstance(self, staticmethod):
        raise TypeError("staticmethod.__call__ expects a staticmethod receiver")
    target = self.__func__
    return target(*args, **kwargs)


def _clover_property_new(cls, /, *args, **kwargs):
    return _clover_property_allocate(cls)


def _clover_property_init(self, /, fget=None, fset=None, fdel=None, doc=None):
    _clover_property_reset(self, fget, fset, fdel)
    from_getter = False
    if doc is None and fget is not None:
        try:
            doc = fget.__doc__
        except AttributeError:
            pass
        from_getter = doc is not None
    _clover_property_set_doc(self, doc, from_getter)


def _clover_property_get(self, obj, owner=None, /):
    getter = _clover_property_getter_slot(self)
    if obj is None:
        if owner is None:
            raise TypeError("__get__(None, None) is invalid")
        return self
    if getter is None:
        raise AttributeError("property has no getter")
    return getter(obj)


def _clover_property_set(self, obj, value, /):
    setter = _clover_property_setter_slot(self)
    if setter is None:
        raise AttributeError("property has no setter")
    setter(obj, value)


def _clover_property_delete(self, obj, /):
    deleter = _clover_property_deleter_slot(self)
    if deleter is None:
        raise AttributeError("property has no deleter")
    deleter(obj)


def _clover_property_copy(self, fget=None, fset=None, fdel=None):
    state = _clover_property_copy_state(self)
    cls = state[0]
    return cls(
        state[1] if fget is None else fget,
        state[2] if fset is None else fset,
        state[3] if fdel is None else fdel,
        state[4],
    )


def _clover_property_getter(self, getter, /):
    return _clover_property_copy(self, fget=getter)


def _clover_property_setter(self, setter, /):
    return _clover_property_copy(self, fset=setter)


def _clover_property_deleter(self, deleter, /):
    return _clover_property_copy(self, fdel=deleter)


def _clover_enumerate_call(cls, /, *args, **kwargs):
    _clover_enumerate_validate_class(cls)
    count = len(args) + len(kwargs)
    # CPython's public enumerate call accepts both named parameters, but its
    # two-argument path requires a lone keyword to be "start".
    if count == 1 or count == 2:
        iterable = None
        start = 0
        if len(args) > 0:
            iterable = args[0]
        if len(args) == 2:
            start = args[1]
        has_iterable = len(args) > 0
        has_start = len(args) == 2
        for entry in kwargs.items():
            name = str.__str__(entry[0])
            if name == "iterable" and not has_iterable:
                iterable = entry[1]
                has_iterable = True
            elif name == "start" and count == 2 and not has_start:
                start = entry[1]
                has_start = True
            else:
                raise TypeError(
                    "'" + str(entry[0]) + "' is an invalid keyword argument for enumerate()"
                )
        if has_iterable:
            start = _clover_enumerate_normalize_start(start)
            source = iter(iterable)
            return _clover_enumerate_allocate(cls, source, start)
    if len(args) == 0:
        raise TypeError("enumerate() missing required argument 'iterable'")
    raise TypeError("enumerate() takes at most 2 arguments (" + str(count) + " given)")


_clover_enumerate_missing = object()


def _clover_enumerate_new(cls, /, *args, **kwargs):
    _clover_enumerate_validate_class(cls)
    positional = len(args)
    remaining = len(kwargs)
    if positional + remaining > 2:
        qualifier = "keyword " if positional == 0 else ""
        raise TypeError(
            "enumerate() takes at most 2 " + qualifier + "arguments ("
            + str(positional + remaining) + " given)"
        )
    # Match CPython's Argument Clinic __new__ entry: required keyword lookup
    # comes first, using the stored dictionary hashes and rich equality.
    if positional > 0:
        iterable = args[0]
    else:
        iterable = kwargs.get("iterable", _clover_enumerate_missing)
        if iterable is _clover_enumerate_missing:
            raise TypeError("enumerate() missing required argument 'iterable' (pos 1)")
        remaining -= 1
    start = 0
    if positional > 1:
        start = args[1]
    elif remaining > 0:
        candidate = kwargs.get("start", _clover_enumerate_missing)
        if candidate is not _clover_enumerate_missing:
            start = candidate
            remaining -= 1
    if remaining > 0:
        if positional > 0:
            duplicate = kwargs.get("iterable", _clover_enumerate_missing)
            if duplicate is not _clover_enumerate_missing:
                raise TypeError(
                    "argument for enumerate() given by name ('iterable') and position (1)"
                )
        for keyword in kwargs:
            if keyword not in ("iterable", "start"):
                diagnostic = str.__str__(str(keyword))
                raise TypeError(
                    "enumerate() got an unexpected keyword argument '" + diagnostic + "'"
                )
        raise TypeError("invalid keyword argument for enumerate()")
    start = _clover_enumerate_normalize_start(start)
    source = iter(iterable)
    return _clover_enumerate_allocate(cls, source, start)


def _clover_enumerate_next(self, /):
    source = _clover_enumerate_source(self)
    item = next(source)
    index = _clover_enumerate_take_index(self)
    return (index, item)


_clover_zip_missing = object()


def _clover_zip_new(cls, /, *iterables, **kwargs):
    _clover_zip_validate_class(cls)
    if len(kwargs) > 1:
        raise TypeError(
            "zip() takes at most 1 keyword argument (" + str(len(kwargs)) + " given)"
        )
    strict = kwargs.get("strict", _clover_zip_missing)
    if strict is _clover_zip_missing:
        for name in kwargs:
            if str.__str__(name) != "strict":
                raise TypeError("zip() got an unexpected keyword argument '" + str(name) + "'")
            raise TypeError("invalid keyword argument for zip()")
        strict = False
    else:
        strict = True if strict else False
    sources = []
    for iterable in iterables:
        __clover_list_append__(sources, iter(iterable))
    return _clover_zip_allocate(cls, __clover_list_to_tuple__(sources), strict)


def _clover_zip_next(self, /):
    sources = _clover_zip_sources(self)
    strict = _clover_zip_strict(self)
    count = len(sources)
    if count == 0:
        raise StopIteration
    row = []
    i = 0
    while i < count:
        try:
            item = next(sources[i])
        except StopIteration:
            if not strict:
                raise
            break
        __clover_list_append__(row, item)
        i += 1
    if i == count:
        return __clover_list_to_tuple__(row)

    # Leave the exhaustion handler before reporting a strict mismatch or
    # final exhaustion, so the discarded source exception is not chained.
    if i > 0:
        suffix = " 1" if i == 1 else "s 1-" + str(i)
        raise ValueError(
            "zip() argument " + str(i + 1) + " is shorter than argument" + suffix
        )
    # Input 1 ended: probe each remaining input once. A yielded item is
    # consumed before reporting a mismatch. Other errors propagate unchanged.
    j = 1
    while j < count:
        try:
            next(sources[j])
        except StopIteration:
            j += 1
        else:
            break
    if j < count:
        suffix = " 1" if j == 1 else "s 1-" + str(j)
        raise ValueError(
            "zip() argument " + str(j + 1) + " is longer than argument" + suffix
        )
    raise StopIteration


def _clover_bytes_join(self, iterable, /):
    sequence = _clover_bytes_join_sequence(self, iterable)
    if sequence is None:
        # CPython acquires an iterator, then materializes that iterator. Keep
        # both __iter__ calls, but retain Clover's no-length-hint boundary.
        try:
            iterator = iter(iterable)
        except TypeError:
            raise TypeError("can only join an iterable")
        sequence = []
        for item in iterator:
            __clover_list_append__(sequence, item)
    return _clover_bytes_join_finish(self, sequence)


def _clover_str_join(self, iterable, /):
    sequence = _clover_str_join_sequence(self, iterable)
    if sequence is None:
        # CPython acquires an iterator, then materializes that iterator. Keep
        # both __iter__ calls, but retain Clover's no-length-hint boundary.
        try:
            iterator = iter(iterable)
        except TypeError:
            raise TypeError("can only join an iterable")
        sequence = []
        for item in iterator:
            __clover_list_append__(sequence, item)
    return _clover_str_join_finish(self, sequence)


# bytearray uses the same new-only construction boundary as dict. Native
# storage operations never enter Python; callbacks live in these managed loops.
def _clover_bytearray_new(cls, /, source=()):
    result = _clover_bytearray_allocate(cls)
    if _clover_bytearray_initialize_native(result, source):
        return result
    for item in source:
        _clover_bytearray_append(result, item)
    return result


def _clover_bytearray_snapshot(source):
    result = _clover_bytearray_allocate(bytearray)
    if _clover_bytearray_copy_native(result, source):
        return result
    for item in source:
        _clover_bytearray_append(result, item)
    return result


def _clover_bytearray_extend(self, source, /):
    if _clover_bytearray_extend_native(self, source):
        return
    staged = _clover_bytearray_snapshot(source)
    _clover_bytearray_extend_native(self, staged)


# Shared by the generic raw loop and the FileIO wrapper. Raw readall observes
# each read override; FileIO readall calls only the retained native primitive.
_clover_rawio_chunk_size = 128 * 1024


def _clover_rawio_index(value):
    if isinstance(value, int):
        return value
    return __clover_call_special__(
        value, "__index__", TypeError, "object cannot be interpreted as an integer"
    )


def _clover_rawio_read(self, size=-1, /):
    _clover_rawio_validate(self)
    size = _clover_rawio_read_size(_clover_rawio_index(size))
    if size < 0:
        return self.readall()
    buffer = bytearray(size)
    count = self.readinto(buffer)
    if count is None:
        return None
    return _clover_rawio_finish_read(buffer, _clover_rawio_index(count), size)


def _clover_rawio_is_eintr(error):
    try:
        return _clover_rawio_errno_is_eintr(_clover_rawio_index(error.errno))
    except BaseException:
        # Match the reference trap: failed errno conversion must not replace
        # the original I/O error being considered for retry.
        return False


def _clover_rawio_readall(self, /):
    _clover_rawio_validate(self)
    result = bytearray()
    while True:
        try:
            chunk = self.read(_clover_rawio_chunk_size)
        except OSError as error:
            if _clover_rawio_is_eintr(error):
                continue
            raise
        if chunk is None:
            if bytearray.__len__(result) == 0:
                return None
            return bytes(result)
        if not isinstance(chunk, bytes):
            raise TypeError('read() should return bytes')
        if bytes.__len__(chunk) == 0:
            return bytes(result)
        bytearray.extend(result, chunk)


def _clover_fileio_readall(self, /):
    result = bytearray()
    while True:
        chunk = _clover_fileio_native_read(self, _clover_rawio_chunk_size)
        if chunk is None:
            if bytearray.__len__(result) == 0:
                return None
            return bytes(result)
        if bytes.__len__(chunk) == 0:
            return bytes(result)
        bytearray.extend(result, chunk)


def _clover_io_check_closed(self, /):
    _clover_io_validate(self)
    try:
        closed = self.closed
    except AttributeError:
        return
    if closed:
        raise ValueError('I/O operation on closed file.')


def _clover_io_enter(self, /):
    _clover_io_check_closed(self)
    return self


def _clover_io_iter(self, /):
    _clover_io_check_closed(self)
    return self


def _clover_io_next(self, /):
    _clover_io_validate(self)
    line = self.readline()
    if len(line) == 0:
        raise StopIteration
    return line


def _clover_io_readline(self, size=-1, /):
    _clover_io_validate(self)
    limit = -1 if size is None else _clover_rawio_read_size(_clover_rawio_index(size))
    result = bytearray()
    while limit < 0 or bytearray.__len__(result) < limit:
        try:
            chunk = self.read(1)
        except OSError as error:
            if _clover_rawio_is_eintr(error):
                continue
            raise
        if not isinstance(chunk, bytes):
            raise OSError(
                "read() should have returned a bytes object, not '" +
                _clover_io_runtime_type(chunk).__name__ + "'"
            )
        if bytes.__len__(chunk) == 0:
            break
        bytearray.extend(result, chunk)
        if bytes.endswith(chunk, b'\n'):
            break
    return bytes(result)


def _clover_io_isatty(self, /):
    _clover_io_check_closed(self)
    return False


# BufferedIOBase's transfer fallbacks contain no buffering policy.
def _clover_bufferedio_read(self, size=-1, /):
    _clover_bufferedio_validate(self)
    _clover_bufferedio_read_size(_clover_rawio_index(size))
    raise _clover_io_unsupported('read')


def _clover_bufferedio_read1(self, size=-1, /):
    _clover_bufferedio_validate(self)
    _clover_bufferedio_read_size(_clover_rawio_index(size))
    raise _clover_io_unsupported('read1')


def _clover_bufferedio_readinto(self, buffer, /):
    size = _clover_bufferedio_readinto_size(self, buffer)
    data = self.read(size)
    return _clover_bufferedio_finish_readinto(buffer, data, size)


def _clover_bufferedio_readinto1(self, buffer, /):
    size = _clover_bufferedio_readinto_size(self, buffer)
    data = self.read1(size)
    return _clover_bufferedio_finish_readinto(buffer, data, size)


_clover_buffered_detached = object()


def _clover_buffered_unattached(raw):
    if raw is _clover_buffered_detached:
        raise ValueError('raw stream has been detached')
    raise ValueError('I/O operation on uninitialized object')


def _clover_buffered_require_attachment(raw):
    if raw is None or raw is _clover_buffered_detached:
        _clover_buffered_unattached(raw)
    return raw


def _clover_buffered_readonly(getter):
    # The public property constructor is installed after trusted bootstrap.
    descriptor = _clover_property_allocate(_clover_bufferedio_property_type)
    _clover_property_init(descriptor, getter)
    return descriptor


class BufferedReader(BufferedIOBase):
    __module__ = '_io'
    _clover_bufferedio_attachment = None
    _busy = False

    def _property_raw(self):
        if not isinstance(self, BufferedReader):
            raise TypeError('BufferedReader property requires a BufferedReader')
        return self._clover_bufferedio_attachment

    @_clover_buffered_readonly
    def raw(self):
        raw = BufferedReader._property_raw(self)
        if raw is _clover_buffered_detached:
            return None
        return raw

    @_clover_buffered_readonly
    def name(self):
        return _clover_buffered_require_attachment(BufferedReader._property_raw(self)).name

    @_clover_buffered_readonly
    def mode(self):
        return _clover_buffered_require_attachment(BufferedReader._property_raw(self)).mode

    @_clover_buffered_readonly
    def closed(self):
        return _clover_buffered_require_attachment(BufferedReader._property_raw(self)).closed

    def __init__(self, raw, buffer_size=_clover_bufferedio_default_buffer_size):
        if hasattr(self, '_busy') and self._busy:
            raise RuntimeError('reentrant call inside BufferedReader')
        size = _clover_rawio_read_size(_clover_rawio_index(buffer_size))
        self._clover_bufferedio_attachment = None
        self._busy = True
        self._pos = 0
        self._end = 0
        try:
            if not raw.readable():
                raise _clover_io_unsupported('File or stream is not readable')
            if size <= 0:
                raise ValueError('buffer size must be strictly positive')
            buffer = bytearray(size)
            self._buffer_size = size
            self._buffer = buffer
            self._clover_bufferedio_attachment = raw
            _clover_bufferedio_set_closed(self, False)
        finally:
            self._busy = False

    def _check_open(self):
        raw = self._clover_bufferedio_attachment
        if raw is None or raw is _clover_buffered_detached:
            _clover_buffered_unattached(raw)
        if _clover_bufferedio_is_locally_closed(self):
            raise ValueError('I/O operation on closed file')

    def _begin(self):
        if self._busy:
            raise RuntimeError('reentrant call inside BufferedReader')
        self._check_open()
        self._busy = True
        return self._clover_bufferedio_attachment

    def _raw_open(self, raw):
        if raw.closed:
            raise ValueError('I/O operation on closed file')

    def _take(self, size):
        data = _clover_bufferedio_copy(self._buffer, self._pos, size)
        self._pos += size
        return data

    def _raw_into(self, raw, buffer, size):
        self._raw_open(raw)
        while True:
            try:
                count = raw.readinto(buffer)
            except OSError as error:
                if _clover_rawio_is_eintr(error):
                    continue
                raise
            if count is None:
                return None
            try:
                count = _clover_rawio_index(count)
            except BaseException:
                raise OSError('raw readinto() failed')
            return _clover_bufferedio_read_count(buffer, count, size)

    def _fill(self, raw):
        # No unread data remains. Replace a scratch buffer resized by a prior
        # raw callback before issuing another full-capacity request.
        self._pos = 0
        self._end = 0
        if bytearray.__len__(self._buffer) != self._buffer_size:
            self._buffer = bytearray(self._buffer_size)
        count = self._raw_into(raw, self._buffer, self._buffer_size)
        if count is not None:
            self._end = count
        return count

    def _read_sized(self, raw, size):
        if size == 0:
            return b''
        available = self._end - self._pos
        if size <= available:
            return self._take(size)
        result = bytearray()
        if available:
            bytearray.extend(result, self._take(available))
        remaining = size - available
        while remaining > 0:
            if remaining >= self._buffer_size:
                wanted = (remaining // self._buffer_size) * self._buffer_size
                buffer = bytearray(wanted)
                count = self._raw_into(raw, buffer, wanted)
                if count is None:
                    if bytearray.__len__(result) == 0:
                        return None
                    break
                if count == 0:
                    break
                bytearray.extend(result, _clover_bufferedio_copy(buffer, 0, count))
                remaining -= count
            else:
                count = self._fill(raw)
                if count is None:
                    if bytearray.__len__(result) == 0:
                        return None
                    break
                if count == 0:
                    break
                take = remaining
                if take > count:
                    take = count
                bytearray.extend(result, self._take(take))
                remaining -= take
        return bytes(result)

    def _read_all(self, raw):
        result = bytearray()
        available = self._end - self._pos
        if available:
            bytearray.extend(result, self._take(available))
        self._raw_open(raw)
        if hasattr(raw, 'readall'):
            chunk = raw.readall()
            if chunk is None:
                if bytearray.__len__(result) == 0:
                    return None
                return bytes(result)
            _clover_bufferedio_bytes_size(chunk)
            if bytearray.__len__(result) == 0:
                return chunk
            bytearray.extend(result, chunk)
            return bytes(result)
        while True:
            try:
                chunk = raw.read()
            except OSError as error:
                if _clover_rawio_is_eintr(error):
                    continue
                raise
            if chunk is None:
                if bytearray.__len__(result) == 0:
                    return None
                break
            if _clover_bufferedio_bytes_size(chunk) == 0:
                break
            bytearray.extend(result, chunk)
        return bytes(result)

    def read(self, size=-1, /):
        if size is None:
            size = -1
        size = _clover_rawio_read_size(_clover_rawio_index(size))
        raw = self._begin()
        try:
            if size < -1:
                raise ValueError('read length must be non-negative or -1')
            if size < 0:
                return self._read_all(raw)
            return self._read_sized(raw, size)
        finally:
            self._busy = False

    def readline(self, size=-1, /):
        remaining = -1 if size is None else _clover_rawio_read_size(_clover_rawio_index(size))
        raw = self._begin()
        try:
            if remaining == 0 and self._pos == self._end:
                self._raw_open(raw)
            chunks = []
            while remaining != 0:
                if self._pos == self._end and not self._fill(raw):
                    break
                end = self._end
                if 0 < remaining < end - self._pos:
                    end = self._pos + remaining
                newline = bytearray.find(self._buffer, b'\n', self._pos, end)
                if newline >= 0:
                    end = newline + 1
                count = end - self._pos
                chunk = self._take(count)
                if newline >= 0 or count == remaining:
                    if not chunks:
                        return chunk
                    chunks.append(chunk)
                    break
                chunks.append(chunk)
                if remaining > 0:
                    remaining -= count
            return b''.join(chunks)
        finally:
            self._busy = False

    def __next__(self, /):
        if _clover_io_runtime_type(self) is BufferedReader:
            line = BufferedReader.readline(self)
        else:
            _clover_buffered_require_attachment(BufferedReader._property_raw(self))
            line = self.readline()
            if not isinstance(line, bytes):
                raise OSError(
                    "readline() should have returned a bytes object, not '" +
                    _clover_io_runtime_type(line).__name__ + "'"
                )
        if bytes.__len__(line) == 0:
            raise StopIteration
        return line

    def read1(self, size=-1, /):
        size = _clover_rawio_read_size(_clover_rawio_index(size))
        raw = self._begin()
        try:
            if size < 0:
                size = self._buffer_size
            available = self._end - self._pos
            if available:
                if size > available:
                    size = available
                return self._take(size)
            if size == 0:
                return b''
            buffer = bytearray(size)
            count = self._raw_into(raw, buffer, size)
            if count is None:
                return b''
            return _clover_bufferedio_copy(buffer, 0, count)
        finally:
            self._busy = False

    def peek(self, size=0, /):
        _clover_rawio_read_size(_clover_rawio_index(size))
        raw = self._begin()
        try:
            if self._pos == self._end:
                self._fill(raw)
            return _clover_bufferedio_copy(self._buffer, self._pos, self._end - self._pos)
        finally:
            self._busy = False

    def _read_into(self, raw, buffer, size, one_raw):
        written = 0
        while written < size:
            available = self._end - self._pos
            if available:
                take = size - written
                if take > available:
                    take = available
                _clover_bufferedio_copy_into(buffer, written, self._buffer, self._pos, take)
                self._pos += take
                written += take
                if written == size:
                    break
            remaining = size - written
            if remaining > self._buffer_size:
                scratch = bytearray(remaining)
                count = self._raw_into(raw, scratch, remaining)
                if count is not None and count > 0:
                    _clover_bufferedio_copy_into(buffer, written, scratch, 0, count)
                    written += count
            elif one_raw and written:
                break
            else:
                count = self._fill(raw)
                if count is not None and count > 0:
                    # Commit this successful transfer before another callback
                    # can fail, including callbacks in a later loop iteration.
                    take = remaining
                    if take > count:
                        take = count
                    _clover_bufferedio_copy_into(buffer, written, self._buffer, self._pos, take)
                    self._pos += take
                    written += take
            if count is None:
                if written == 0:
                    return None
                break
            if count == 0 or one_raw:
                break
        return written

    def readinto(self, buffer, /):
        size = _clover_bufferedio_readinto_size(self, buffer)
        raw = self._begin()
        try:
            return self._read_into(raw, buffer, size, False)
        finally:
            self._busy = False

    def readinto1(self, buffer, /):
        size = _clover_bufferedio_readinto_size(self, buffer)
        raw = self._begin()
        try:
            return self._read_into(raw, buffer, size, True)
        finally:
            self._busy = False

    def tell(self):
        raw = self._begin()
        try:
            position = _clover_rawio_read_size(_clover_rawio_index(raw.tell()))
            if position < 0:
                raise OSError('tell() returned an invalid position')
            position -= self._end - self._pos
            if position < 0:
                return 0
            return position
        finally:
            self._busy = False

    def seek(self, offset, whence=0, /):
        offset = _clover_rawio_read_size(_clover_rawio_index(offset))
        whence = _clover_bufferedio_seek_whence(_clover_rawio_index(whence))
        raw = self._begin()
        try:
            self._raw_open(raw)
            if not raw.seekable():
                raise _clover_io_unsupported('File or stream is not seekable')
            if whence == 1:
                offset -= self._end - self._pos
            position = _clover_rawio_read_size(_clover_rawio_index(raw.seek(offset, whence)))
            if position < 0:
                raise OSError('seek() returned an invalid position')
            self._pos = 0
            self._end = 0
            return position
        finally:
            self._busy = False

    def readable(self):
        self._check_open()
        return self._clover_bufferedio_attachment.readable()

    def writable(self):
        return False

    def seekable(self):
        self._check_open()
        return self._clover_bufferedio_attachment.seekable()

    def fileno(self):
        self._check_open()
        return self._clover_bufferedio_attachment.fileno()

    def isatty(self):
        self._check_open()
        return self._clover_bufferedio_attachment.isatty()

    def flush(self):
        # Stateless delegation: IOBase.close invokes this while close owns the
        # operation guard. Reads/seeks remain protected during that callback.
        self._check_open()
        return self._clover_bufferedio_attachment.flush()

    def close(self):
        _clover_buffered_require_attachment(self._clover_bufferedio_attachment)
        if _clover_bufferedio_is_locally_closed(self):
            return None
        raw = self._begin()
        try:
            if raw.closed:
                _clover_bufferedio_set_closed(self, True)
                return None
            try:
                IOBase.close(self)
            finally:
                raw.close()
        finally:
            self._busy = False

    def detach(self):
        raw = self._begin()
        try:
            self.flush()
            self._clover_bufferedio_attachment = _clover_buffered_detached
            self._pos = 0
            self._end = 0
            return raw
        finally:
            self._busy = False


class BufferedWriter(BufferedIOBase):
    __module__ = '_io'
    _clover_bufferedio_attachment = None

    def _property_raw(self):
        if not isinstance(self, BufferedWriter):
            raise TypeError('BufferedWriter property requires a BufferedWriter')
        return self._clover_bufferedio_attachment

    @_clover_buffered_readonly
    def raw(self):
        raw = BufferedWriter._property_raw(self)
        if raw is _clover_buffered_detached:
            return None
        return raw

    @_clover_buffered_readonly
    def name(self):
        return _clover_buffered_require_attachment(BufferedWriter._property_raw(self)).name

    @_clover_buffered_readonly
    def mode(self):
        return _clover_buffered_require_attachment(BufferedWriter._property_raw(self)).mode

    @_clover_buffered_readonly
    def closed(self):
        return _clover_buffered_require_attachment(BufferedWriter._property_raw(self)).closed

    def __init__(self, raw, buffer_size=_clover_bufferedio_default_buffer_size):
        if hasattr(self, '_busy') and self._busy:
            raise RuntimeError('reentrant call inside BufferedWriter')
        size = _clover_rawio_read_size(_clover_rawio_index(buffer_size))
        self._clover_bufferedio_attachment = None
        self._busy = True
        try:
            if not raw.writable():
                raise _clover_io_unsupported('File or stream is not writable')
            if size <= 0:
                raise ValueError('buffer size must be strictly positive')
            self._buffer_size = size
            self._buffer = bytearray()
            self._start = 0
            self._clover_bufferedio_attachment = raw
            _clover_bufferedio_set_closed(self, False)
        finally:
            self._busy = False

    def _check_open(self):
        raw = self._clover_bufferedio_attachment
        if raw is None or raw is _clover_buffered_detached:
            _clover_buffered_unattached(raw)
        if _clover_bufferedio_is_locally_closed(self):
            raise ValueError('I/O operation on closed file')

    def _begin(self):
        if self._busy:
            raise RuntimeError('reentrant call inside BufferedWriter')
        self._check_open()
        self._busy = True
        return self._clover_bufferedio_attachment

    def _raw_open(self, raw):
        if raw.closed:
            raise ValueError('I/O operation on closed file')

    def _pending(self):
        return bytearray.__len__(self._buffer) - self._start

    def _append(self, data, start, count):
        if count:
            bytearray.extend(self._buffer, bytes.__getitem__(data, slice(start, start + count)))

    def _raw_write(self, raw, data):
        self._raw_open(raw)
        size = _clover_bufferedio_bytes_size(data)
        while True:
            try:
                count = raw.write(data)
            except OSError as error:
                if _clover_rawio_is_eintr(error):
                    continue
                raise
            if count is None:
                return None
            try:
                count = _clover_rawio_index(count)
            except BaseException:
                raise OSError('raw write() returned an invalid count')
            return _clover_bufferedio_write_count(count, size)

    def _blocked(self, accepted):
        return BlockingIOError(_clover_io_eagain,
                               'write could not complete without blocking', accepted)

    def _flush_buffer(self, raw):
        while self._pending():
            size = self._pending()
            data = _clover_bufferedio_copy(self._buffer, self._start, size)
            count = self._raw_write(raw, data)
            if count is None:
                raise self._blocked(0)
            # Zero is valid in CPython: retry the same suffix without progress.
            self._start += count
        bytearray.clear(self._buffer)
        self._start = 0

    def write(self, data, /):
        data = _clover_bufferedio_write_bytes(data)
        size = _clover_bufferedio_bytes_size(data)
        raw = self._begin()
        try:
            self._raw_open(raw)
            if size < self._buffer_size and size <= self._buffer_size - bytearray.__len__(self._buffer):
                self._append(data, 0, size)
                return size
            try:
                self._flush_buffer(raw)
            except BlockingIOError as error:
                # Reclaim a consumed prefix only after trying the old suffix.
                # Its physical tail, not logical pending size, gates fast writes.
                if self._start:
                    del self._buffer[:self._start]
                    self._start = 0
                accepted = self._buffer_size - self._pending()
                if accepted > size:
                    accepted = size
                self._append(data, 0, accepted)
                if accepted == size:
                    return size
                raise BlockingIOError(error.errno, error.strerror, accepted)
            written = 0
            while size - written >= self._buffer_size:
                chunk = bytes.__getitem__(data, slice(written, size))
                count = self._raw_write(raw, chunk)
                if count is None:
                    accepted = self._buffer_size
                    self._append(data, written, accepted)
                    written += accepted
                    if written == size:
                        return size
                    raise self._blocked(written)
                written += count
            self._append(data, written, size - written)
            return size
        finally:
            self._busy = False

    def flush(self):
        raw = self._begin()
        try:
            self._raw_open(raw)
            self._flush_buffer(raw)
        finally:
            self._busy = False

    def tell(self):
        raw = self._begin()
        try:
            self._raw_open(raw)
            position = _clover_rawio_read_size(_clover_rawio_index(raw.tell()))
            if position < 0:
                raise OSError('tell() returned an invalid position')
            return position + self._pending()
        finally:
            self._busy = False

    def seek(self, offset, whence=0, /):
        offset = _clover_rawio_read_size(_clover_rawio_index(offset))
        whence = _clover_bufferedio_seek_whence(_clover_rawio_index(whence))
        raw = self._begin()
        try:
            self._raw_open(raw)
            if not raw.seekable():
                raise _clover_io_unsupported('File or stream is not seekable')
            self._flush_buffer(raw)
            position = _clover_rawio_read_size(_clover_rawio_index(raw.seek(offset, whence)))
            if position < 0:
                raise OSError('seek() returned an invalid position')
            return position
        finally:
            self._busy = False

    def readable(self):
        return False

    def writable(self):
        self._check_open()
        return self._clover_bufferedio_attachment.writable()

    def seekable(self):
        self._check_open()
        return self._clover_bufferedio_attachment.seekable()

    def fileno(self):
        self._check_open()
        return self._clover_bufferedio_attachment.fileno()

    def isatty(self):
        self._check_open()
        return self._clover_bufferedio_attachment.isatty()

    def detach(self):
        if self._busy:
            raise RuntimeError('reentrant call inside BufferedWriter')
        self._check_open()
        # flush may be overridden; do not hold its own operation guard here.
        self.flush()
        raw = self._begin()
        try:
            self._clover_bufferedio_attachment = _clover_buffered_detached
            bytearray.clear(self._buffer)
            self._start = 0
            return raw
        finally:
            self._busy = False

    def close(self):
        raw = _clover_buffered_require_attachment(self._clover_bufferedio_attachment)
        if _clover_bufferedio_is_locally_closed(self):
            return None
        if self._busy:
            raise RuntimeError('reentrant call inside BufferedWriter')
        self._busy = True
        try:
            if raw.closed:
                _clover_bufferedio_set_closed(self, True)
                return None
        finally:
            self._busy = False
        try:
            # Match the public override boundary: flush takes its own guard.
            self.flush()
        finally:
            raw = self._clover_bufferedio_attachment
            self._busy = True
            try:
                _clover_bufferedio_set_closed(self, True)
                if raw is not None and raw is not _clover_buffered_detached:
                    raw.close()
            finally:
                self._busy = False


def _clover_make_standard_stream(text_io_wrapper, file_io, fd, mode, bad_fd, directory):
    try:
        raw = file_io(fd, mode, closefd=False)
    except OSError as error:
        if error.errno == bad_fd or error.errno == directory:
            return None
        raise
    if mode == 'rb':
        return text_io_wrapper(BufferedReader(raw, 8192), newline='\n')
    is_stderr = fd == 2
    line_buffering = is_stderr or raw.isatty()
    return text_io_wrapper(
        BufferedWriter(raw), newline='\n', line_buffering=line_buffering,
        write_through=False)


def _clover_install_standard_streams(text_io_wrapper, file_io, bad_fd, directory):
    global _clover_original_output_streams
    sys.stdin = _clover_make_standard_stream(
        text_io_wrapper, file_io, 0, 'rb', bad_fd, directory)
    sys.__stdin__ = sys.stdin
    sys.stdout = _clover_make_standard_stream(
        text_io_wrapper, file_io, 1, 'wb', bad_fd, directory)
    sys.__stdout__ = sys.stdout
    sys.stderr = _clover_make_standard_stream(
        text_io_wrapper, file_io, 2, 'wb', bad_fd, directory)
    sys.__stderr__ = sys.stderr
    _clover_original_output_streams = (sys.stdout, sys.stderr)


def _clover_flush_standard_streams():
    attempted = []

    def flush_once(stream):
        if stream is None:
            return
        for previous in attempted:
            if stream is previous:
                return
        attempted.append(stream)
        try:
            stream.flush()
        except BaseException:
            pass

    # Look up each current stream when needed. Its callback can write to a
    # replaced startup stream, so flush the retained originals afterward.
    for name in ("stdout", "stderr"):
        try:
            stream = getattr(sys, name)
        except BaseException:
            continue
        flush_once(stream)
    for stream in _clover_original_output_streams:
        flush_once(stream)


# Structured Unicode errors retain the ordinary ExceptionObject layout. Managed
# attribute operations use the interpreter's ordinary attribute path.
def _clover_unicode_encode_init(self, encoding, obj, start, end, reason, /):
    if not isinstance(self, UnicodeEncodeError):
        raise TypeError('UnicodeEncodeError.__init__ requires an encode error')
    BaseException.__init__(self, encoding, obj, start, end, reason)
    self.encoding = encoding
    self.object = obj
    self.start = start
    self.end = end
    self.reason = reason


def _clover_unicode_decode_init(self, encoding, obj, start, end, reason, /):
    if not isinstance(self, UnicodeDecodeError):
        raise TypeError('UnicodeDecodeError.__init__ requires a decode error')
    BaseException.__init__(self, encoding, obj, start, end, reason)
    self.encoding = encoding
    self.object = obj
    self.start = start
    self.end = end
    self.reason = reason


def _clover_unicode_encode_str(self, /):
    if not isinstance(self, UnicodeEncodeError):
        raise TypeError('UnicodeEncodeError.__str__ requires an encode error')
    return _clover_unicode_encode_format(
        self.encoding, self.object, self.start, self.end, self.reason
    )


def _clover_unicode_decode_str(self, /):
    if not isinstance(self, UnicodeDecodeError):
        raise TypeError('UnicodeDecodeError.__str__ requires a decode error')
    return _clover_unicode_decode_format(
        self.encoding, self.object, self.start, self.end, self.reason
    )


def _clover_str_splitlines(self, /, keepends=False):
    if not isinstance(self, str):
        raise TypeError("str.splitlines expects a str receiver")
    keepends = True if keepends else False
    return _clover_str_splitlines_impl(self, keepends)


def _clover_bytes_splitlines(self, /, keepends=False):
    if not isinstance(self, bytes):
        raise TypeError("bytes.splitlines expects a bytes receiver")
    keepends = True if keepends else False
    return _clover_bytes_splitlines_impl(self, keepends)


def _clover_bytearray_splitlines(self, /, keepends=False):
    if not isinstance(self, bytearray):
        raise TypeError("bytearray.splitlines expects a bytearray receiver")
    keepends = True if keepends else False
    return _clover_bytearray_splitlines_impl(self, keepends)


_clover_hex_missing_separator = object()


def _clover_hex_checked_separator(sep):
    if sep is _clover_hex_missing_separator:
        return None
    if len(sep) != 1:
        raise ValueError("sep must be length 1.")
    return sep


def _clover_bytes_hex(self, /, sep=_clover_hex_missing_separator, bytes_per_sep=1):
    """Return a lowercase hexadecimal string for the bytes."""
    if not isinstance(self, bytes):
        raise TypeError("bytes.hex expects a bytes receiver")
    group = _clover_binary_hex_group(bytes_per_sep)
    return _clover_bytes_hex_impl(self, _clover_hex_checked_separator(sep), group)


def _clover_bytearray_hex(self, /, sep=_clover_hex_missing_separator,
                          bytes_per_sep=1):
    """Return a lowercase hexadecimal string for the bytearray."""
    if not isinstance(self, bytearray):
        raise TypeError("bytearray.hex expects a bytearray receiver")
    group = _clover_binary_hex_group(bytes_per_sep)
    return _clover_bytearray_hex_impl(
        self, _clover_hex_checked_separator(sep), group
    )


def _clover_int_to_bytes(self, /, length=1, byteorder="big", *, signed=False):
    """Return the integer as bytes of the given length and byte order."""
    _clover_int_to_bytes_preflight(self, length, byteorder)
    is_signed = True if signed else False
    return _clover_int_to_bytes_impl(self, length, byteorder, is_signed)


def _clover_int_from_bytes_source(source):
    if _clover_int_from_bytes_has_bytes_hook(source):
        result = __clover_call_special__(
            source, "__bytes__", TypeError, "object has no __bytes__"
        )
        if not isinstance(result, bytes):
            raise TypeError("__bytes__ returned non-bytes")
        return result
    if isinstance(source, bytes) or isinstance(source, bytearray):
        return source
    if isinstance(source, str):
        raise TypeError("cannot convert string to bytes")
    try:
        iterator = iter(source)
    except TypeError:
        raise TypeError("cannot convert object to bytes")
    result = _clover_bytearray_allocate(bytearray)
    while True:
        try:
            item = next(iterator)
        except StopIteration:
            return result
        if not isinstance(item, int):
            item = __clover_call_special__(
                item, "__index__", TypeError,
                "object cannot be interpreted as an integer"
            )
        _clover_bytearray_append(result, item)


def _clover_int_from_bytes(cls, /, bytes, byteorder="big", *, signed=False):
    """Return the integer represented by the given array of bytes."""
    if not isinstance(byteorder, str):
        raise TypeError("int.from_bytes byteorder must be str")
    is_signed = True if signed else False
    little_endian = _clover_int_from_bytes_is_little_endian(byteorder)
    source = _clover_int_from_bytes_source(bytes)
    result = _clover_int_from_bytes_impl(source, little_endian, is_signed)
    if cls is int:
        return result
    return cls(result)


def _clover_float_fromhex(cls, string, /):
    """Create a floating-point number from a hexadecimal string."""
    value = _clover_float_fromhex_impl(string)
    if cls is float:
        return value
    return cls(value)


def _clover_weakref_eq(self, other, /):
    if not isinstance(self, _clover_weakref_type):
        raise TypeError("weakref.__eq__ expects a weak reference receiver")
    if not isinstance(other, _clover_weakref_type):
        return NotImplemented
    left = self()
    right = other()
    if left is None or right is None:
        return self is other
    return left == right


def _clover_weakref_ne(self, other, /):
    if not isinstance(self, _clover_weakref_type):
        raise TypeError("weakref.__ne__ expects a weak reference receiver")
    if not isinstance(other, _clover_weakref_type):
        return NotImplemented
    left = self()
    right = other()
    if left is None or right is None:
        return self is not other
    return left != right
