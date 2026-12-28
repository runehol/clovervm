"""Read, edit, and write INI configuration."""

# Parse and lookup semantics referenced to CPython Lib/configparser.py v3.14.10.
# Portions of the diagnostics, interpolation, read_dict, and section proxy
# behavior are adapted from that file.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

__all__ = [
    "ConfigParser", "RawConfigParser", "DEFAULTSECT", "MAX_INTERPOLATION_DEPTH",
    "InterpolationError", "InterpolationSyntaxError", "InterpolationMissingOptionError",
    "InterpolationDepthError", "NoSectionError", "NoOptionError",
    "DuplicateSectionError", "DuplicateOptionError", "ParsingError",
    "MissingSectionHeaderError", "MultilineContinuationError", "InvalidWriteError",
]

DEFAULTSECT = "DEFAULT"
MAX_INTERPOLATION_DEPTH = 10
_UNSET = object()


class Error(Exception):
    """Base class for configuration parser errors."""

    def __init__(self, msg=""):
        Exception.__init__(self, msg)
        self.message = msg

    def __repr__(self):
        return self.message

    __str__ = __repr__


class InvalidWriteError(Error):
    """Raised when an option key would be parsed as a header or split at a delimiter."""


class InterpolationError(Error):
    """Base class for interpolation errors."""

    def __init__(self, option, section, msg):
        self._init_details(option, section, msg, (option, section, msg))

    def _init_details(self, option, section, message, args):
        Exception.__init__(self, *args)
        self.option = option
        self.section = section
        self.message = message


class InterpolationSyntaxError(InterpolationError):
    """Raised when an option contains invalid interpolation syntax."""


class InterpolationMissingOptionError(InterpolationError):
    """Raised when a substitution refers to a missing option."""

    def __init__(self, option, section, rawval, reference):
        message = "".join((
            "Bad value substitution: option ", repr(option), " in section ",
            repr(section), " contains an interpolation key ", repr(reference),
            " which is not a valid option name. Raw value: ", repr(rawval),
        ))
        self._init_details(option, section, message, (option, section, rawval, reference))
        self.reference = reference


class InterpolationDepthError(InterpolationError):
    """Raised when substitutions are nested too deeply."""

    def __init__(self, option, section, rawval):
        message = "".join((
            "Recursion limit exceeded in value substitution: option ", repr(option),
            " in section ", repr(section), " contains an interpolation key which cannot be ",
            "substituted in ", str(MAX_INTERPOLATION_DEPTH), " steps. Raw value: ", repr(rawval),
        ))
        self._init_details(option, section, message, (option, section, rawval))


class NoSectionError(Error):
    def __init__(self, section):
        Exception.__init__(self, section)
        self.section = section
        self.message = "".join(("No section: ", repr(section)))


class NoOptionError(Error):
    def __init__(self, option, section):
        Exception.__init__(self, option, section)
        self.option = option
        self.section = section
        self.message = "No option " + repr(option) + " in section: " + repr(section)


def _duplicate_message(kind, description, source, lineno):
    if source is None:
        return "".join((kind.capitalize(), " ", description, " already exists"))
    location = "While reading from " + repr(source)
    if lineno is not None:
        location += " [line " + str(lineno).rjust(2) + "]"
    return location + ": " + kind + " " + description + " already exists"


class DuplicateSectionError(Error):
    def __init__(self, section, source=None, lineno=None):
        Exception.__init__(self, section, source, lineno)
        self.section = section
        self.source = source
        self.lineno = lineno
        self.message = _duplicate_message("section", repr(section), source, lineno)


class DuplicateOptionError(Error):
    def __init__(self, section, option, source=None, lineno=None):
        Exception.__init__(self, section, option, source, lineno)
        self.section = section
        self.option = option
        self.source = source
        self.lineno = lineno
        description = repr(option) + " in section " + repr(section)
        self.message = _duplicate_message("option", description, source, lineno)


def _error_line(lineno, line):
    return "\n\t[line " + str(lineno).rjust(2) + "]: " + repr(line)


class ParsingError(Error):
    def __init__(self, source, *args):
        Exception.__init__(self, source)
        self.source = source
        self.errors = []
        self.message = "Source contains parsing errors: " + repr(source)
        if args:
            self.append(*args)

    def append(self, lineno, line):
        self.errors.append((lineno, line))
        self.message += _error_line(lineno, line)


def _line_error(message, filename, lineno, line):
    return message + "\nfile: " + repr(filename) + ", line: " + str(lineno) + "\n" + repr(line)


class MissingSectionHeaderError(ParsingError):
    def __init__(self, filename, lineno, line):
        Exception.__init__(self, filename, lineno, line)
        self.source = filename
        self.lineno = lineno
        self.line = line
        self.message = _line_error("File contains no section headers.", filename, lineno, line)


class MultilineContinuationError(ParsingError):
    def __init__(self, filename, lineno, line):
        Exception.__init__(self, filename, lineno, line)
        self.source = filename
        self.lineno = lineno
        self.line = line
        self.message = _line_error(
            "Key without value continued with an indented line.", filename, lineno, line
        )


class _StringLines:
    def __init__(self, string):
        if string is None:
            string = ""
        if not isinstance(string, str):
            raise TypeError("read_string() requires a string or None")
        self._string = string
        self._length = str.__len__(string)
        self._start = 0

    def __iter__(self):
        return self

    def __next__(self):
        start = self._start
        if start == self._length:
            raise StopIteration
        end = str.find(self._string, "\n", start)
        if end == -1:
            end = self._length
        else:
            end += 1
        self._start = end
        return str.__getitem__(self._string, slice(start, end))


def _comment_prefixes(prefixes):
    if not prefixes:
        return ()
    strings = []
    for prefix in prefixes:
        if not isinstance(prefix, str):
            raise TypeError("comment prefixes must be strings")
        strings.append(str.__str__(prefix))
    return tuple(strings)


def _unpack_pair(item):
    # Read one item beyond the pair to detect surplus values without draining
    # an arbitrary iterator.
    iterator = iter(item)
    count = 0
    try:
        key = next(iterator)
        count = 1
        value = next(iterator)
    except StopIteration:
        pass
    else:
        try:
            next(iterator)
        except StopIteration:
            return key, value
        raise ValueError("too many values to unpack (expected 2)")
    # Iterator exhaustion is consumed before reporting the malformed pair.
    raise ValueError("not enough values to unpack (expected 2, got " + str(count) + ")")


def _reference_end(text, name_start):
    """Return the end of a nonempty name followed by ')s', or -1."""
    close = text.find(")", name_start)
    if close > name_start and text[close + 1:close + 2] == "s":
        return close + 2
    return -1


def _validate_interpolation(value):
    # CPython removes escapes first, then references, and reports the offset
    # of the first remaining percent in that shortened string.
    text = str.replace(value, "%%", "")
    start = 0
    removed = 0
    while True:
        percent = text.find("%", start)
        if percent == -1:
            return
        if text[percent + 1:percent + 2] == "(":
            end = _reference_end(text, percent + 2)
            if end != -1:
                removed += end - percent
                start = end
                continue
        raise ValueError(
            "invalid interpolation syntax in " + repr(value)
            + " at position " + str(percent - removed)
        )


def _invalid_percent(option, section, rest):
    return InterpolationSyntaxError(
        option, section, "'%' must be followed by '%' or '(', found: " + repr(rest)
    )


def _consume_nonstring_override(text, section, option, parts):
    # items() keeps override objects as supplied. Follow CPython's slice
    # protocol until the object is consumed or returns a real string.
    while not isinstance(text, str):
        if not text:
            return ""
        percent = text.find("%")
        if percent < 0:
            parts.append(text)
            return ""
        if percent > 0:
            parts.append(text[:percent])
            text = text[percent:]
        kind = text[1:2]
        if kind == "%":
            parts.append("%")
            text = text[2:]
            continue
        if kind == "(":
            if not isinstance(text, str):
                raise TypeError(
                    "expected string or bytes-like object, got " + repr(text.__class__.__name__)
                )
            if str.startswith(text, "%("):
                # This reference is already being consumed in the current step.
                return str.__str__(text)
            raise InterpolationSyntaxError(
                option, section, "bad interpolation variable reference " + repr(text)
            )
        raise _invalid_percent(option, section, text)
    return text


def _expand_interpolation(parser, section, option, text, layers, parts, depth):
    # Diagnostics look up the stored outer option at each step, ignoring vars.
    raw_value = parser.get(section, option, raw=True, fallback=text)
    if depth > MAX_INTERPOLATION_DEPTH:
        raise InterpolationDepthError(option, section, raw_value)
    if not isinstance(text, str):
        text = _consume_nonstring_override(text, section, option, parts)
    if not text:
        return
    # Offsets refer to the stored characters, including on str subclasses.
    text = str.__str__(text)

    start = 0
    while True:
        percent = text.find("%", start)
        if percent == -1:
            parts.append(text if start == 0 else text[start:])
            return
        if percent > start:
            parts.append(text[start:percent])
        kind = text[percent + 1:percent + 2]
        if kind == "%":
            parts.append("%")
            start = percent + 2
            continue
        if kind != "(":
            raise _invalid_percent(option, section, text[percent:])

        name_start = percent + 2
        end = _reference_end(text, name_start)
        if end == -1:
            raise InterpolationSyntaxError(
                option, section, "bad interpolation variable reference " + repr(text[percent:])
            )
        name = parser.optionxform(text[name_start:end - 2])
        for values in layers:
            try:
                value = values[name]
            except KeyError:
                continue
            break
        else:
            raise InterpolationMissingOptionError(option, section, raw_value, name)
        # A literal terminal value does not use another expansion level.
        if "%" in value:
            _expand_interpolation(parser, section, option, value, layers, parts, depth + 1)
        else:
            parts.append(value)
        start = end


def _interpolate(parser, section, option, value, layers):
    parts = []
    _expand_interpolation(parser, section, option, value, layers, parts, 1)
    return "".join(parts)


class _Section:
    def __init__(self, name):
        self.name = name
        self.options = {}


class _SectionProxy:
    """Access options in a parser's current section of this name."""

    def __init__(self, parser, name):
        self._parser = parser
        self._name = name

    def __getitem__(self, key):
        if not self._parser.has_option(self._name, key):
            raise KeyError(key)
        return self._parser.get(self._name, key)

    def __setitem__(self, key, value):
        self._parser._validate_option_value(key, value)
        return self._parser.set(self._name, key, value)

    def __delitem__(self, key):
        if not (
            self._parser.has_option(self._name, key)
            and self._parser.remove_option(self._name, key)
        ):
            raise KeyError(key)

    def __contains__(self, key):
        return self._parser.has_option(self._name, key)


class RawConfigParser:
    """Read, edit, and write INI values without interpolation."""

    _interpolation_enabled = False

    BOOLEAN_STATES = {
        "1": True, "yes": True, "true": True, "on": True,
        "0": False, "no": False, "false": False, "off": False,
    }

    def __init__(
        self, defaults=None, dict_type=dict, allow_no_value=False, *,
        delimiters=("=", ":"), comment_prefixes=("#", ";"),
        inline_comment_prefixes=None, strict=True, empty_lines_in_values=True,
        default_section=DEFAULTSECT,
    ):
        if dict_type is not dict:
            raise TypeError("dict_type must be dict")
        hash(default_section)
        self._sections = {}
        self._defaults = {}
        self.default_section = default_section
        self._strict = strict
        self._empty_lines_in_values = empty_lines_in_values
        delimiters = tuple(delimiters)
        if not delimiters:
            raise ValueError("at least one delimiter is required")
        strings = []
        for delimiter in delimiters:
            if not isinstance(delimiter, str):
                raise TypeError("delimiters must be strings")
            delimiter = str.__str__(delimiter)
            if not delimiter or len(delimiter.split()) != 1 or delimiter.strip() != delimiter:
                raise ValueError("delimiters must be nonempty strings without whitespace")
            strings.append(delimiter)
        self._delimiters = tuple(strings)
        self._allow_no_value = bool(allow_no_value)
        self._comment_prefixes = _comment_prefixes(comment_prefixes)
        self._inline_comment_prefixes = _comment_prefixes(inline_comment_prefixes)
        if defaults:
            self._read_defaults(defaults)

    def _read_defaults(self, defaults):
        for item in defaults.items():
            self._defaults[self.optionxform(item[0])] = item[1]

    def defaults(self):
        return self._defaults

    def sections(self):
        return list(self._sections)

    def has_section(self, section):
        return section in self._sections

    def __getitem__(self, section):
        default_section = self.default_section
        if section != default_section:
            if not self.has_section(section):
                raise KeyError(section)
            name = self._sections[section].name
        else:
            # The default section also requires a hashable lookup key.
            hash(section)
            name = default_section
        return _SectionProxy(self, name)

    def add_section(self, section):
        if section == self.default_section:
            raise ValueError("".join(("Invalid section name: ", repr(section))))
        if section in self._sections:
            raise DuplicateSectionError(section)
        self._sections[section] = _Section(section)

    def remove_section(self, section):
        existed = section in self._sections
        if existed:
            del self._sections[section]
        return existed

    def _mutation_options(self, section):
        if not section or section == self.default_section:
            return self._defaults
        try:
            return self._sections[section].options
        except KeyError:
            pass
        # Raise after handling the lookup error to avoid displaying it as context.
        raise NoSectionError(section)

    def _validate_option_value(self, option, value):
        if not isinstance(option, str):
            raise TypeError("option keys must be strings")
        if not self._allow_no_value or value:
            if not isinstance(value, str):
                raise TypeError("option values must be strings")

    def set(self, section, option, value=None):
        # The raw parser truth-tests the value before resolving the section.
        if bool(value) and self._interpolation_enabled:
            _validate_interpolation(value)
        options = self._mutation_options(section)
        options[self.optionxform(option)] = value

    def remove_option(self, section, option):
        options = self._mutation_options(section)
        option = self.optionxform(option)
        existed = option in options
        if existed:
            del options[option]
        return existed

    def options(self, section):
        try:
            names = self._sections[section].options.copy()
        except KeyError:
            raise NoSectionError(section)
        names.update(self._defaults)
        return list(names)

    def items(self, section, raw=False, vars=None):
        """Return the option names and values for an explicit section."""
        values = self._defaults.copy()
        try:
            values.update(self._sections[section].options)
        except KeyError:
            if section != self.default_section:
                raise NoSectionError(section)

        keys = list(values)
        if vars:
            for item in vars.items():
                pair = _unpack_pair(item)
                values[self.optionxform(pair[0])] = pair[1]

        # Match the raw flag's truth test even when there are no options.
        interpolate = not bool(raw) and self._interpolation_enabled
        if interpolate:
            layers = (values,)
        result = []
        for key in keys:
            value = values[key]
            if interpolate:
                value = _interpolate(self, section, key, value, layers)
            result.append((key, value))
        return result

    def optionxform(self, optionstr):
        return optionstr.lower()

    def has_option(self, section, option):
        if not section or section == self.default_section:
            return self.optionxform(option) in self._defaults
        if section not in self._sections:
            return False
        option = self.optionxform(option)
        return option in self._sections[section].options or option in self._defaults

    def _lookup_layers(self, section, vars):
        try:
            section_options = self._sections[section].options
        except KeyError:
            if section != self.default_section:
                raise NoSectionError(section)
            section_options = {}

        overrides = {}
        if vars:
            for item in vars.items():
                value = item[1]
                if value is not None:
                    value = str(value)
                overrides[self.optionxform(item[0])] = value
        return overrides, section_options, self._defaults

    def get(self, section, option, *, raw=False, vars=None, fallback=_UNSET):
        try:
            layers = self._lookup_layers(section, vars)
        except NoSectionError:
            if fallback is _UNSET:
                raise
            return fallback
        option = self.optionxform(option)
        for options in layers:
            try:
                value = options[option]
            except KeyError:
                continue
            # RawConfigParser evaluates this flag after a successful lookup.
            if bool(raw) or not self._interpolation_enabled or value is None:
                return value
            return _interpolate(self, section, option, value, layers)
        if fallback is not _UNSET:
            return fallback
        raise NoOptionError(option, section)

    def _get_converted(self, section, option, convert, raw, vars, fallback, kwargs):
        try:
            return convert(self.get(section, option, raw=raw, vars=vars, **kwargs))
        except Error as error:
            if fallback is _UNSET or not (
                isinstance(error, NoSectionError) or isinstance(error, NoOptionError)
            ):
                raise
            return fallback

    def getint(self, section, option, *, raw=False, vars=None, fallback=_UNSET, **kwargs):
        return self._get_converted(section, option, int, raw, vars, fallback, kwargs)

    def getfloat(self, section, option, *, raw=False, vars=None, fallback=_UNSET, **kwargs):
        return self._get_converted(section, option, float, raw, vars, fallback, kwargs)

    def getboolean(self, section, option, *, raw=False, vars=None, fallback=_UNSET, **kwargs):
        return self._get_converted(
            section, option, self._convert_to_boolean, raw, vars, fallback, kwargs
        )

    def _convert_to_boolean(self, value):
        if value.lower() not in self.BOOLEAN_STATES:
            raise ValueError("Not a boolean: " + str(value))
        return self.BOOLEAN_STATES[value.lower()]

    def write(self, fp, space_around_delimiters=True):
        """Write this configuration to a text sink."""
        spaced = bool(space_around_delimiters)
        delimiter = self._delimiters[0]
        if spaced:
            delimiter = " " + delimiter + " "
        if self._defaults:
            self._write_section(fp, self.default_section, self._defaults.items(), delimiter)
        for section in self._sections:
            options = self._sections[section].options
            self._write_section(fp, section, options.items(), delimiter)

    def _write_section(self, fp, section, items, delimiter):
        fp.write("".join(("[", str(section), "]\n")))
        for item in items:
            key = item[0]
            value = item[1]
            self._validate_key_contents(key)
            if value is None and self._allow_no_value:
                suffix = ""
            else:
                text = str(value).replace("\r\n", "\n").replace("\r", "\n")
                suffix = delimiter + text.replace("\n", "\n\t")
            # Converted text can still be a subclass with arithmetic hooks.
            fp.write("".join((str(key), str(suffix), "\n")))
        fp.write("\n")

    def _validate_key_contents(self, key):
        if not isinstance(key, str):
            raise TypeError("option keys must be strings to write")
        # CPython's header pattern is anchored here and needs at least one
        # character between '[' and a closing ']' on the first line.
        if str.startswith(key, "["):
            line_end = str.find(key, "\n")
            if line_end == -1:
                line_end = str.__len__(key)
            if str.find(key, "]", 2, line_end) != -1:
                message = "".join(("Cannot write key ", str(key), "; begins with section pattern"))
                raise InvalidWriteError(message)
        for delimiter in self._delimiters:
            if delimiter in key:
                message = "".join(("Cannot write key ", str(key), "; contains delimiter ", delimiter))
                raise InvalidWriteError(message)

    def read(self, filenames, encoding=None):
        """Read POSIX INI files in order and return the successfully read paths."""
        import io
        from pathlib import PurePosixPath

        if isinstance(filenames, (str, PurePosixPath)):
            filenames = (filenames,)
        read_ok = []
        for filename in filenames:
            try:
                with io.open(filename, encoding=encoding) as stream:
                    path = stream.name
                    self.read_file(stream, source=filename)
            except OSError:
                continue
            read_ok.append(path)
        return read_ok

    def read_string(self, string, source="<string>"):
        """Read an INI string, preserving LF and CRLF in diagnostics."""
        self.read_file(_StringLines(string), source)

    def read_dict(self, dictionary, source="<dict>"):
        """Read section and option mappings in their items() order."""
        seen = {}
        for section_item in dictionary.items():
            section_pair = _unpack_pair(section_item)
            section = str(section_pair[0])
            try:
                self.add_section(section)
            except DuplicateSectionError:
                if self._strict and section in seen:
                    raise
            except ValueError:
                if self._strict and section in seen:
                    raise
            seen[section] = None
            for option_item in section_pair[1].items():
                option_pair = _unpack_pair(option_item)
                key = self.optionxform(str(option_pair[0]))
                value = option_pair[1]
                if value is not None:
                    value = str(value)
                seen_key = (section, key)
                if self._strict and seen_key in seen:
                    raise DuplicateOptionError(section, key, source)
                seen[seen_key] = None
                # set() runs the mutation hooks, including optionxform again.
                self.set(section, key, value)

    def read_file(self, f, source=None):
        """Read an iterable yielding one text line at a time."""
        if source is None:
            try:
                source = f.name
            except AttributeError:
                source = "<???>"
        try:
            self._read(f, source)
        finally:
            # Iterator callbacks can observe the fragments while a read is active.
            self._join_values(self._defaults)
            for section in self._sections.values():
                self._join_values(section.options)

    def _join_values(self, options):
        for item in options.items():
            value = item[1]
            if isinstance(value, list):
                options[item[0]] = "\n".join(value).rstrip()

    def _strip_comments(self, text):
        for prefix in self._comment_prefixes:
            if text.startswith(prefix):
                return ""
        end = len(text)
        for prefix in self._inline_comment_prefixes:
            start = text.find(prefix)
            while 0 <= start and start < end:
                if start == 0 or text[start - 1].isspace():
                    end = start
                    break
                start = text.find(prefix, start + 1)
        if end < len(text):
            return text[:end].rstrip()
        if text and text[-1].isspace():
            return text.rstrip()
        return text

    def _split_option(self, text):
        end = len(text)
        delimiter_length = 0
        for delimiter in self._delimiters:
            start = text.find(delimiter)
            if start != -1 and start < end:
                end = start
                delimiter_length = len(delimiter)
        if delimiter_length:
            value = text[end + delimiter_length:].strip()
            if "\n" not in value:
                return text[:end].rstrip(), value
        elif self._allow_no_value:
            return text, None
        return None

    def _read(self, lines, source):
        seen_sections = {}
        seen_options = {}
        errors = []
        section = None
        options = None
        option = None
        indent = None

        for numbered_line in enumerate(lines, 1):
            lineno = numbered_line[0]
            original = numbered_line[1]
            line = str.__str__(str(original))
            trimmed = original.strip()
            text = self._strip_comments(str.__str__(trimmed))
            has_comments = trimmed != text
            if not text:
                if not self._empty_lines_in_values:
                    indent = None
                elif not has_comments and option and options[option] is not None:
                    options[option].append("")
                continue

            next_indent = 0
            if line and line[0].isspace():
                unindented = line.lstrip()
                if unindented:
                    next_indent = len(line) - len(unindented)
            if option and indent is not None and next_indent > indent:
                if options[option] is None:
                    raise MultilineContinuationError(source, lineno, line)
                options[option].append(text)
                continue
            indent = next_indent

            # Continuations have already taken precedence over headers.
            if text.startswith("["):
                line_end = text.find("\n")
                if line_end == -1:
                    line_end = len(text)
                close = text.rfind("]", 0, line_end)
                if close > 1:
                    section = text[1:close]
                    if section in self._sections:
                        if self._strict:
                            if section in seen_sections:
                                raise DuplicateSectionError(section, source, lineno)
                        options = self._sections[section].options
                    elif section == self.default_section:
                        options = self._defaults
                    else:
                        new_section = _Section(section)
                        self._sections[section] = new_section
                        options = new_section.options
                    if options is not self._defaults:
                        seen_sections[section] = None
                    option = None
                    continue

            if options is None:
                raise MissingSectionHeaderError(source, lineno, line)
            parts = self._split_option(text)
            if parts is None:
                errors.append(ParsingError(source, lineno, line))
                continue
            key = parts[0]
            value = parts[1]
            if not key:
                errors.append(ParsingError(source, lineno, line))
            option = self.optionxform(key)
            seen_key = (section, option)
            if self._strict:
                if seen_key in seen_options:
                    raise DuplicateOptionError(section, option, source, lineno)
            seen_options[seen_key] = None
            options[option] = None if value is None else [value]

        if errors:
            error = errors[0]
            messages = [error.message]
            for additional in errors[1:]:
                item = additional.errors[0]
                error.errors.append(item)
                messages.append(_error_line(item[0], item[1]))
            error.message = "".join(messages)
            raise error


class ConfigParser(RawConfigParser):
    """Read, edit, and write INI values with optional basic interpolation."""

    _interpolation_enabled = True

    def __init__(
        self, defaults=None, dict_type=dict, allow_no_value=False, *,
        delimiters=("=", ":"), comment_prefixes=("#", ";"),
        inline_comment_prefixes=None, strict=True, empty_lines_in_values=True,
        default_section=DEFAULTSECT, interpolation=_UNSET,
    ):
        if interpolation is not _UNSET and interpolation is not None:
            raise TypeError("interpolation must be None when supplied")
        self._interpolation_enabled = interpolation is _UNSET
        RawConfigParser.__init__(
            self, defaults, dict_type, allow_no_value, delimiters=delimiters,
            comment_prefixes=comment_prefixes, inline_comment_prefixes=inline_comment_prefixes,
            strict=strict, empty_lines_in_values=empty_lines_in_values,
            default_section=default_section,
        )

    def _read_defaults(self, defaults):
        # Constructor defaults use read_dict's coercion but defer syntax
        # validation until an interpolating read.
        enabled = self._interpolation_enabled
        self._interpolation_enabled = False
        try:
            self.read_dict({self.default_section: defaults})
        finally:
            self._interpolation_enabled = enabled

    def add_section(self, section):
        if not isinstance(section, str):
            raise TypeError("section names must be strings")
        RawConfigParser.add_section(self, section)

    def set(self, section, option, value=None):
        self._validate_option_value(option, value)
        RawConfigParser.set(self, section, option, value)
