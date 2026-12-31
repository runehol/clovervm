"""Warning filters and emission from explicit source locations."""

import sys as _sys

__all__ = ["warn_explicit", "simplefilter", "resetwarnings",
           "showwarning", "formatwarning"]

filters = [
    ("default", None, DeprecationWarning, "__main__", 0),
    ("ignore", None, DeprecationWarning, None, 0),
    ("ignore", None, PendingDeprecationWarning, None, 0),
    ("ignore", None, ImportWarning, None, 0),
    ("ignore", None, ResourceWarning, None, 0),
]
_filters_version = 1
_once_registry = {}
_unspecified_module = object()
# The reference converts filter line numbers to ssize_t when evaluating a row.
_filter_line_min = -9223372036854775808
_filter_line_max = 9223372036854775807


def _filters_mutated():
    global _filters_version
    _filters_version += 1


def simplefilter(action, category=Warning, lineno=0, append=False):
    """Insert a filter for a category and optional line number."""
    if action not in ("error", "ignore", "always", "all", "default", "module", "once"):
        raise ValueError("invalid action: %r" % (action,))
    if not isinstance(lineno, int):
        raise TypeError("lineno must be an int")
    if lineno < 0:
        raise ValueError("lineno must be an int >= 0")
    entry = (action, None, category, None, lineno)
    if append:
        if entry not in filters:
            filters.append(entry)
    else:
        try:
            filters.remove(entry)
        except ValueError:
            pass
        filters.insert(0, entry)
    _filters_mutated()


def resetwarnings():
    """Clear the active filter list."""
    filters.clear()
    _filters_mutated()


def formatwarning(message, category, filename, lineno, line=None):
    """Format a warning with an optional source line."""
    text = "%s:%s: %s: %s\n" % (filename, lineno, category.__name__, message)
    if line:
        text += "  %s\n" % line.strip()
    return text


_original_formatwarning = formatwarning


def showwarning(message, category, filename, lineno, file=None, line=None):
    """Write a warning to a stream, defaulting to the current sys.stderr."""
    if file is None:
        file = getattr(_sys, "stderr", None)
        if file is None:
            return
    try:
        formatter = formatwarning
    except NameError:
        formatter = _original_formatwarning
    text = formatter(message, category, filename, lineno, line)
    try:
        file.write(text)
    except OSError:
        pass


_original_showwarning = showwarning


def _already_warned(registry, key):
    version = dict.get(registry, "version")
    if version.__class__ is int and version == _filters_version:
        return dict.get(registry, key)
    dict.clear(registry)
    dict.__setitem__(registry, "version", _filters_version)
    return False


def _select_action(category, module, lineno):
    for entry in filters:
        filter_module = entry[3]
        if filter_module is not None and not isinstance(module, str):
            raise TypeError("module must be a string to match a module filter")
        module_matches = filter_module is None or module == filter_module
        category_matches = issubclass(category, entry[2])
        filter_lineno = int.__int__(entry[4])
        if filter_lineno < _filter_line_min or filter_lineno > _filter_line_max:
            raise OverflowError("Python int too large to convert to C ssize_t")
        if (module_matches and category_matches
                and (filter_lineno == 0 or lineno == filter_lineno)):
            return str.__str__(entry[0])
    return "default"


def warn_explicit(message, category, filename, lineno, module=_unspecified_module,
                  registry=None, module_globals=None, source=None):
    """Issue a warning at an explicit location, subject to the active filters."""
    if not isinstance(filename, str):
        raise TypeError("filename must be a string")
    if not isinstance(lineno, int):
        raise TypeError("lineno must be an int")
    lineno = int.__int__(lineno)
    if lineno < -2147483648 or lineno > 2147483647:
        raise OverflowError("Python int too large to convert to C int")
    if module_globals is not None and not isinstance(module_globals, dict):
        raise TypeError("module_globals must be a dict or None")
    if module is None:
        return
    if module is _unspecified_module:
        module = str.__str__(filename) or "<unknown>"
        if module.endswith(".py"):
            module = module[:-3]
    elif isinstance(module, str):
        module = str.__str__(module)
    if registry is not None and not isinstance(registry, dict):
        raise TypeError("registry must be a dict or None")

    if isinstance(message, Warning):
        category = message.__class__
        warning = message
        text = str(message)
    else:
        if not isinstance(category, type) or not issubclass(category, Warning):
            raise TypeError("category must be a Warning subclass")
        warning = category(message)
        text = message

    if registry is not None:
        key = (text, category, lineno)
        if _already_warned(registry, key):
            return

    action = _select_action(category, module, lineno)
    if action == "ignore":
        return
    if action == "error":
        raise warning
    if action not in ("always", "all"):
        if registry is not None:
            dict.__setitem__(registry, key, True)
        if action == "once" or (action == "module" and registry is not None):
            if registry is None:
                registry = _once_registry
            group_key = (text, category)
            if _already_warned(registry, group_key):
                return
            dict.__setitem__(registry, group_key, True)
        elif action not in ("default", "module"):
            raise RuntimeError("unrecognized action in warnings.filters: %r" % (action,))

    try:
        hook = showwarning
    except NameError:
        hook = _original_showwarning
    hook(warning, category, filename, lineno, None, None)
