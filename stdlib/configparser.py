"""Read, edit, and write raw INI configuration."""

# Parse and lookup semantics referenced to CPython Lib/configparser.py v3.14.10.
# Portions of the diagnostics and read_dict are adapted from that file.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

__all__ = [
    "RawConfigParser", "DEFAULTSECT", "NoSectionError", "NoOptionError",
    "DuplicateSectionError", "DuplicateOptionError", "ParsingError",
    "MissingSectionHeaderError", "MultilineContinuationError", "InvalidWriteError",
]

DEFAULTSECT = "DEFAULT"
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


class RawConfigParser:
    """Read, edit, and write INI values without interpolation."""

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
            for item in defaults.items():
                self._defaults[self.optionxform(item[0])] = item[1]

    def defaults(self):
        return self._defaults

    def sections(self):
        return list(self._sections)

    def has_section(self, section):
        return section in self._sections

    def add_section(self, section):
        if section == self.default_section:
            raise ValueError("".join(("Invalid section name: ", repr(section))))
        if section in self._sections:
            raise DuplicateSectionError(section)
        self._sections[section] = {}

    def remove_section(self, section):
        existed = section in self._sections
        if existed:
            del self._sections[section]
        return existed

    def _mutation_options(self, section):
        if not section or section == self.default_section:
            return self._defaults
        try:
            return self._sections[section]
        except KeyError:
            pass
        # Raise after handling the lookup error to avoid displaying it as context.
        raise NoSectionError(section)

    def set(self, section, option, value=None):
        # The raw parser truth-tests the value before resolving the section.
        bool(value)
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
            names = self._sections[section].copy()
        except KeyError:
            raise NoSectionError(section)
        names.update(self._defaults)
        return list(names)

    def items(self, section, raw=False, vars=None):
        """Return the raw option names and values for an explicit section."""
        values = self._defaults.copy()
        try:
            values.update(self._sections[section])
        except KeyError:
            if section != self.default_section:
                raise NoSectionError(section)

        keys = list(values)
        if vars:
            for item in vars.items():
                pair = _unpack_pair(item)
                values[self.optionxform(pair[0])] = pair[1]

        # Match the raw flag's truth test even when there are no options.
        bool(raw)
        result = []
        for key in keys:
            result.append((key, values[key]))
        return result

    def optionxform(self, optionstr):
        return optionstr.lower()

    def has_option(self, section, option):
        if not section or section == self.default_section:
            return self.optionxform(option) in self._defaults
        if section not in self._sections:
            return False
        option = self.optionxform(option)
        return option in self._sections[section] or option in self._defaults

    def _lookup_layers(self, section, vars):
        try:
            section_options = self._sections[section]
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
            bool(raw)
            return value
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
            self._write_section(fp, section, self._sections[section].items(), delimiter)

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
            for options in self._sections.values():
                self._join_values(options)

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
                        options = self._sections[section]
                    elif section == self.default_section:
                        options = self._defaults
                    else:
                        options = {}
                        self._sections[section] = options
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
