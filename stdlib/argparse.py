"""Managed command-line argument parsing."""

import sys as _sys

__all__ = ["ArgumentError", "ArgumentParser", "ArgumentTypeError", "Namespace"]

_MISSING = object()
_OPERAND = object()
_DELIMITER = object()
_PARSER = object()

# Keep recursion state outside the parsed attributes.
_namespace_comparisons = []
_namespace_reprs = []


class Namespace:
    """An attribute container for parsed arguments."""

    def __init__(self, **kwargs):
        for name in kwargs:
            setattr(self, name, kwargs[name])

    def __contains__(self, name):
        return name in vars(self).keys()

    def __eq__(self, other):
        if not isinstance(other, Namespace):
            return NotImplemented
        if self is other:
            return True
        for pair in _namespace_comparisons:
            if pair[0] is self and pair[1] is other:
                raise RecursionError("maximum recursion depth exceeded in comparison")
        _namespace_comparisons.append((self, other))
        try:
            left = vars(self)
            right = vars(other)
            if len(left) != len(right):
                return False
            for name in left.keys():
                try:
                    value = left[name]
                except KeyError:
                    continue
                try:
                    other_value = right[name]
                except KeyError:
                    return False
                if value is not other_value and not value == other_value:
                    return False
            return True
        finally:
            _namespace_comparisons.pop()

    def __repr__(self):
        for active in _namespace_reprs:
            if active is self:
                raise RecursionError("maximum recursion depth exceeded")
        _namespace_reprs.append(self)
        try:
            attributes = vars(self)
            entries = []
            for name in attributes.keys():
                entries.append((name, attributes[name]))
            pairs = []
            extra = {}
            for entry in entries:
                name = entry[0]
                value = entry[1]
                if _ascii_identifier(name):
                    pairs.append(name + "=" + repr(value))
                else:
                    extra[name] = value
            if extra:
                pairs.append("**" + repr(extra))
            return self.__class__.__name__ + "(" + ", ".join(pairs) + ")"
        finally:
            _namespace_reprs.pop()


def _ascii_identifier(name):
    if not name or not name.isascii():
        return False
    if not (name[0].isalpha() or name[0] == "_"):
        return False
    return name.replace("_", "a").isalnum()


class ArgumentError(Exception):
    """An argument definition or parse error."""

    def __init__(self, argument, message):
        Exception.__init__(self, argument, message)
        self.argument_name = None if argument is None else argument._name()
        self.message = message

    def __str__(self):
        if self.argument_name is None:
            return self.message
        return "argument " + self.argument_name + ": " + self.message


class ArgumentTypeError(Exception):
    """A converter can raise this to supply its own error message."""


class _Action:
    def __init__(self, options, dest, nargs, const, default,
                 converter, choices, required, metavar, help_text):
        self.option_strings = options
        self.dest = dest
        self.nargs = nargs
        self.const = const
        self.default = default
        self.type = converter
        self.choices = choices
        self.required = required
        self.metavar = metavar
        self.help = help_text

    def _name(self):
        if self.option_strings:
            return "/".join(self.option_strings)
        if self.metavar is not None:
            return self.metavar
        return self.dest

    def _convert(self, token):
        converter = self.type
        if converter is None:
            return token
        try:
            return converter(token)
        except ArgumentTypeError as error:
            raise ArgumentError(self, str(error))
        except TypeError:
            raise self._invalid_value(token)
        except ValueError:
            raise self._invalid_value(token)

    def _invalid_value(self, token):
        name = getattr(self.type, "__name__", repr(self.type))
        return ArgumentError(self, "invalid " + str(name) + " value: " + repr(token))

    def _check_choice(self, value):
        choices = self.choices
        if choices is None:
            return
        if isinstance(choices, str):
            # A string supplies individual characters as choices.
            for index in range(len(choices)):
                if value == choices[index]:
                    return
        elif value in choices:
            return
        display_value = repr(str(value))
        names = []
        for choice in _choice_items(self.choices):
            names.append(repr(str(choice)))
        raise ArgumentError(self, "invalid choice: " + display_value
                            + " (choose from " + ", ".join(names) + ")")

    def _value(self, tokens):
        if self.nargs == 0:
            return self.const
        if not tokens and self.nargs == "?":
            value = self.const if self.option_strings else self.default
            return self._convert(value) if isinstance(value, str) else value
        if not tokens and self.nargs == "*" and not self.option_strings:
            return [] if self.default is None else self.default
        if len(tokens) == 1 and self.nargs in (None, "?"):
            value = self._convert(tokens[0])
            self._check_choice(value)
            return value
        values = []
        for token in tokens:
            values.append(self._convert(token))
        for value in values:
            self._check_choice(value)
        return values

    def _usage_metavar(self):
        if self.metavar is not None:
            return self.metavar
        if self.choices is None:
            return self.dest.upper() if self.option_strings else self.dest
        names = []
        for choice in _choice_items(self.choices):
            names.append(str(choice))
        return "{" + ",".join(names) + "}"

    def _usage(self, *, grouped=False):
        name = None if self.nargs == 0 else self._usage_metavar()
        if self.nargs == "?":
            name = "[" + name + "]"
        elif self.nargs == "*":
            name = "[" + name + " ...]"
        elif self.nargs == "+":
            name = name + " [" + name + " ...]"
        if not self.option_strings:
            return name
        option = self.option_strings[0]
        if self.nargs != 0:
            option += " " + name
        return option if grouped or self.required else "[" + option + "]"


class _SubParsersAction(_Action):
    def __init__(self, prog, parser_class, dest, required, metavar, help_text):
        _Action.__init__(self, [], dest, _PARSER, None, None, None, {},
                         required, metavar, help_text)
        self._prog_prefix = prog
        self._parser_class = parser_class
        self._help_rows = []

    def add_parser(self, name, **kwargs):
        """Register a named command and return its parser."""
        if not isinstance(name, str):
            raise TypeError("subparser name must be a string")
        if name in self.choices:
            raise ValueError("conflicting subparser: " + name)
        aliases = list(kwargs.pop("aliases", ()))
        for alias in aliases:
            if not isinstance(alias, str):
                raise TypeError("subparser aliases must be strings")
            if alias in self.choices:
                raise ValueError("conflicting subparser alias: " + alias)
        help_text = kwargs.pop("help", _MISSING)
        if kwargs.get("prog") is None:
            kwargs["prog"] = self._prog_prefix + " " + name
        parser = self._parser_class(**kwargs)
        self.choices[name] = parser
        for alias in aliases:
            self.choices[alias] = parser
        if help_text is not _MISSING:
            label = name
            if aliases:
                label += " (" + ", ".join(aliases) + ")"
            self._help_rows.append(("  " + label, help_text))
        return parser

    def _name(self):
        if self.metavar is not None:
            return self._usage_metavar()
        if self.dest is not _MISSING:
            return self.dest
        return self._usage_metavar() if self.choices else None

    def _usage(self):
        return self._usage_metavar() + " ..."

    def _parse_command(self, argv, command_index, namespace, extras):
        command = argv[command_index]
        self._check_choice(command)
        if self.dest is not _MISSING:
            setattr(namespace, self.dest, command)
        try:
            parser = self.choices[command]
        except KeyError:
            # A namespace setter can remove the command after choice validation.
            raise ArgumentError(self, "unknown parser " + repr(command)
                                + " (choices: " + ", ".join(self.choices) + ")")
        # Child defaults can overwrite parent values, including explicit ones.
        result = parser.parse_known_args(argv[command_index + 1:], None)
        child_attributes = vars(result[0])
        for name in child_attributes.keys():
            setattr(namespace, name, child_attributes[name])
        extras.extend(result[1])


def _choice_items(choices):
    if not isinstance(choices, str):
        return choices
    items = []
    for index in range(len(choices)):
        items.append(choices[index])
    return items


def _looks_negative(token):
    if len(token) < 2 or token[0] != "-":
        return False
    index = 2 if token[1] == "." else 1
    return index < len(token) and token[index] in "0123456789"


def _parse(parser, args, namespace, *, allow_extras):
    argv = _sys.argv[1:] if args is None else list(args)
    if namespace is None:
        namespace = Namespace()
    for action in parser._actions:
        if (action is not parser._help_action and action.dest is not _MISSING
                and not hasattr(namespace, action.dest)):
            setattr(namespace, action.dest, action.default)

    if parser.exit_on_error:
        try:
            extras = parser._parse_args(argv, namespace)
        except ArgumentError as error:
            parser.error(str(error))
            if allow_extras:
                return namespace, argv
            return namespace
    else:
        extras = parser._parse_args(argv, namespace)

    if allow_extras:
        return namespace, extras
    if extras:
        message = "unrecognized arguments: " + " ".join(extras)
        if parser.exit_on_error:
            parser.error(message)
        else:
            raise ArgumentError(None, message)
    return namespace


def _help_text_width():
    import os

    try:
        columns = int(os.getenv("COLUMNS") or "0")
    except ValueError:
        columns = 0
    if columns > 0:
        return max(columns - 2, 11)
    return 78


def _format_help_text(text, prog, width, indent=""):
    if text is None:
        return ""
    if not isinstance(text, str):
        raise TypeError("parser help text must be a string or None")
    if "%(prog)" in text:
        text = text % {"prog": prog}

    # Collapse ASCII whitespace on the stored string, like the default formatter.
    for character in "\t\n\r\v\f":
        if str.find(text, character) != -1:
            text = str.replace(text, character, " ")
    words = []
    for word in str.split(text, " "):
        if word:
            words.append(word)
    text = " ".join(words).strip()
    if not text:
        return ""

    import textwrap

    return textwrap.fill(text, max(width - len(indent), 11),
                         initial_indent=indent, subsequent_indent=indent)


def _append_help_section(lines, title, rows, width, description=None):
    if not (rows or description or (title is not None and description is not None)):
        return
    lines.append("\n")
    if title is not None:
        lines.append(str(title) + ":\n")
    if description:
        lines.append(description + "\n")
    if rows and description is not None and (title is not None or description):
        lines.append("\n")
    for row in rows:
        help_text = row[1]
        line = "  " + row[0]
        if help_text:
            line = line.ljust(width + 2) + "  " + str(help_text)
        lines.append(line + "\n")


class _ArgumentGroup:
    def __init__(self, parser, index, title, description):
        self._parser = parser
        self._index = index
        self.title = title
        self.description = description

    def add_argument(self, *names, **kwargs):
        """Register an argument under this group's heading in help."""
        action = self._parser._build_action(names, kwargs)
        self._parser._register_action(action, help_group=self._index)
        return action

    def add_argument_group(self, *args, **kwargs):
        raise ValueError("argument groups cannot be nested")


class _MutuallyExclusiveGroup:
    def __init__(self, parser, required):
        self._parser = parser
        self.required = required
        self._actions = []

    def add_argument(self, *names, **kwargs):
        """Register an optional argument as a member of this group."""
        action = self._parser._build_action(names, kwargs)
        if not action.option_strings or action.required:
            raise ValueError("mutually exclusive arguments must be optional")
        self._parser._register_action(action)
        self._actions.append(action)
        return action


class ArgumentParser:
    """Parse command-line arguments into a namespace."""

    def __init__(self, prog=None, *, description=None, epilog=None,
                 add_help=True, exit_on_error=True, allow_abbrev=True):
        if prog is None:
            import posixpath
            prog = posixpath.basename(_sys.argv[0])
        if not isinstance(prog, str):
            raise TypeError("prog must be a string")
        self.prog = prog
        self.description = description
        self.epilog = epilog
        self.add_help = add_help
        self.exit_on_error = exit_on_error
        self.allow_abbrev = allow_abbrev
        self._actions = []
        self._argument_groups = []
        self._exclusive_groups = []
        self._positionals = []
        self._options = {}
        self._has_negative_option = False
        self._help_action = None
        self._subparsers = None
        if add_help:
            self._help_action = _Action(
                ["-h", "--help"], None, 0, None, None, None, None, False, None,
                "show this help message and exit")
            self._register_action(self._help_action)

    def add_subparsers(self, *, dest=_MISSING, required=False, metavar=None,
                       help=None, prog=None):
        """Register a final positional argument that selects a command."""
        if self._subparsers is not None:
            raise ValueError("cannot have multiple subparser arguments")
        if dest is not _MISSING and not isinstance(dest, str):
            raise TypeError("dest must be a string")
        if metavar is not None and not isinstance(metavar, str):
            raise ValueError("metavar must be a string")
        if prog is None:
            parts = [self.prog]
            for action in self._positionals:
                parts.append(action._usage())
            prog = " ".join(parts).strip()
        elif not isinstance(prog, str):
            raise TypeError("prog must be a string")
        action = _SubParsersAction(prog, self.__class__, dest, required, metavar, help)
        self._register_action(action)
        self._subparsers = action
        return action

    def add_argument(self, *names, **kwargs):
        """Register one positional argument or one or more option spellings."""
        entry = self._build_action(names, kwargs)
        self._register_action(entry)
        return entry

    def add_argument_group(self, title=None, description=None):
        """Create a help section for related arguments."""
        group = _ArgumentGroup(self, len(self._argument_groups), title, description)
        self._argument_groups.append(group)
        return group

    def add_mutually_exclusive_group(self, *, required=False):
        """Create a group that accepts at most one of its optional arguments."""
        group = _MutuallyExclusiveGroup(self, required)
        self._exclusive_groups.append(group)
        return group

    def _build_action(self, names, kwargs):
        dest = kwargs.pop("dest", _MISSING)
        keyword_positional = not names
        if keyword_positional:
            if dest is _MISSING:
                raise TypeError("add_argument requires a name")
            names = (dest,)
            dest = _MISSING
        for name in names:
            if not isinstance(name, str):
                raise TypeError("argument names must be strings")
            if not name:
                raise ValueError("argument names must not be empty")

        positional = keyword_positional or (len(names) == 1 and not names[0].startswith("-"))
        options = []
        if positional:
            if dest is not _MISSING:
                raise TypeError(
                    "dest supplied twice for positional argument, did you mean metavar?")
            dest = names[0]
        else:
            first_long = None
            for name in names:
                if not name.startswith("-"):
                    raise ValueError("invalid option string " + repr(name)
                                     + ": must start with a character '-'")
                if name.startswith("--") and len(name) > 2 and "=" not in name:
                    if first_long is None:
                        first_long = name
                elif len(name) != 2 or name == "--" or "=" in name:
                    raise ValueError("unsupported option string " + repr(name))
                options.append(name)
            if dest is _MISSING or dest is None:
                spelling = names[0] if first_long is None else first_long
                dest = spelling.lstrip("-").replace("-", "_")

        action = kwargs.pop("action", None)
        if action is None:
            action = "store"
        nargs = kwargs.pop("nargs", _MISSING)
        const = kwargs.pop("const", _MISSING)
        default = kwargs.pop("default", _MISSING)
        converter = kwargs.pop("type", _MISSING)
        choices = kwargs.pop("choices", _MISSING)
        required = kwargs.pop("required", _MISSING)
        metavar = kwargs.pop("metavar", _MISSING)
        help_text = kwargs.pop("help", None)
        for keyword in kwargs:
            raise TypeError("unexpected argument keyword " + repr(keyword))
        if positional and required is not _MISSING:
            raise TypeError("'required' is an invalid argument for positionals")
        if action == "store":
            if nargs is _MISSING:
                nargs = None
            if nargs not in (None, "?") and not (positional and nargs in ("*", "+")):
                raise ValueError("unsupported nargs " + repr(nargs))
            if const is not _MISSING and const is not None and nargs != "?":
                raise ValueError("nargs must be '?' to supply const")
            if const is _MISSING:
                const = None
            if default is _MISSING:
                default = None
        elif action == "store_true" or action == "store_false":
            for pair in (("nargs", nargs), ("const", const), ("type", converter),
                         ("choices", choices), ("metavar", metavar)):
                if pair[1] is not _MISSING:
                    raise TypeError(action + " does not accept " + pair[0])
            if positional:
                raise ValueError("action " + repr(action)
                                 + " is not valid for positional arguments")
            nargs = 0
            const = action == "store_true"
            if default is _MISSING:
                default = not const
        else:
            raise ValueError("unknown action " + repr(action))

        if converter is _MISSING:
            converter = None
        if converter is not None and not callable(converter):
            raise TypeError(repr(converter) + " is not callable")
        if choices is _MISSING:
            choices = None
        if choices is not None and not isinstance(choices, (list, tuple, str)):
            raise TypeError("choices must be a list, tuple, or string")
        if metavar is _MISSING:
            metavar = None
        if metavar is not None and not isinstance(metavar, str):
            raise ValueError("metavar must be a string")
        if positional:
            required = nargs is None or nargs == "+"
        elif required is _MISSING:
            required = False
        if not isinstance(dest, str):
            raise TypeError("dest must be a string")

        entry = _Action(options, dest, nargs, const, default,
                        converter, choices, required, metavar, help_text)
        if choices is not None and metavar is None:
            # The reference validates the generated metavar before checking aliases.
            entry._usage_metavar()
        return entry

    def _register_action(self, entry, *, help_group=None):
        options = entry.option_strings
        negative_option = False
        if not self._has_negative_option:
            for option in options:
                if _looks_negative(option):
                    negative_option = True
        conflicts = []
        for option in options:
            if option in self._options:
                conflicts.append(option)
        if conflicts:
            label = "conflicting option string"
            if len(conflicts) != 1:
                label += "s"
            raise ArgumentError(entry, label + ": " + ", ".join(conflicts))
        if not options and self._positionals and self._positionals[-1].nargs is not None:
            raise ValueError("only the final positional may have variable nargs")

        entry._index = len(self._actions)
        entry._help_group = help_group
        self._actions.append(entry)
        if not options:
            self._positionals.append(entry)
        for option in options:
            self._options[option] = entry
        if negative_option:
            self._has_negative_option = True

    def _exclusive_memberships(self):
        memberships = {}
        for group in self._exclusive_groups:
            members = group._actions[:]
            membership = (group.required, members)
            for action in members:
                memberships[action._index] = membership
        return memberships

    def format_usage(self):
        """Return a plain one-line usage summary."""
        parts = []
        if self.prog:
            parts.append(self.prog)
        memberships = self._exclusive_memberships() if self._exclusive_groups else None
        for action in self._actions:
            if not action.option_strings:
                continue
            membership = None if memberships is None else memberships.get(action._index)
            if membership is None:
                parts.append(action._usage())
                continue
            required = membership[0]
            members = membership[1]
            if action is not members[0]:
                continue
            if len(members) == 1:
                parts.append(action._usage(grouped=required))
                continue
            alternatives = []
            for member in members:
                alternatives.append(member._usage(grouped=True))
            usage = " | ".join(alternatives)
            if required:
                parts.append("(" + usage + ")")
            else:
                parts.append("[" + usage + "]")
        for action in self._positionals:
            part = action._usage()
            if part:
                parts.append(part)
        return "usage: " + " ".join(parts) + "\n"

    def format_help(self):
        """Return plain usage, parser text, and argument descriptions."""
        option_rows = []
        positional_rows = []
        group_rows = {}
        width = 0
        for action in self._actions:
            if action.option_strings:
                label = ", ".join(action.option_strings)
                if action.nargs != 0:
                    metavar = action._usage_metavar()
                    if action.nargs == "?":
                        metavar = "[" + metavar + "]"
                    label += " " + metavar
                rows = option_rows
            else:
                label = action._usage_metavar()
                rows = positional_rows
            if action._help_group is not None:
                rows = group_rows.get(action._help_group)
                if rows is None:
                    rows = []
                    group_rows[action._help_group] = rows
            rows.append((label, action.help))
            width = max(width, len(label))
            if action is self._subparsers:
                for row in action._help_rows:
                    rows.append(row)
                    width = max(width, len(row[0]))

        # Keep a long label from widening every help row.
        width = min(width, 24)
        # Rendering user-supplied text can mutate later sections.
        groups = []
        for group in self._argument_groups:
            groups.append((group._index, group.title, group.description))
        lines = [self.format_usage()]
        description = self.description
        epilog = self.epilog
        if description is not None or epilog is not None or groups:
            text_width = _help_text_width()
            text = _format_help_text(description, self.prog, text_width)
            if text:
                lines.append("\n" + text + "\n")
        _append_help_section(lines, "positional arguments", positional_rows, width)
        _append_help_section(lines, "options", option_rows, width)
        for group in groups:
            text = None
            if group[2] is not None:
                text = _format_help_text(group[2], self.prog, text_width, "  ")
            _append_help_section(lines, group[1], group_rows.get(group[0], ()), width, text)
        if epilog is not None:
            text = _format_help_text(epilog, self.prog, text_width)
            if text:
                lines.append("\n" + text + "\n")
        return "".join(lines)

    def _print_message(self, message, file):
        if message:
            stream = file or _sys.stderr
            try:
                stream.write(message)
            except AttributeError:
                pass
            except OSError:
                pass

    def print_usage(self, file=None):
        if file is None:
            file = _sys.stdout
        self._print_message(self.format_usage(), file)

    def print_help(self, file=None):
        if file is None:
            file = _sys.stdout
        self._print_message(self.format_help(), file)

    def exit(self, status=0, message=None):
        if message:
            self._print_message(message, _sys.stderr)
        _sys.exit(status)

    def error(self, message):
        self.print_usage(_sys.stderr)
        self.exit(2, self.prog + ": error: " + message + "\n")

    def _classify(self, token):
        if not isinstance(token, str):
            raise TypeError("arguments must be strings")
        if token == "" or token[0] != "-":
            return _OPERAND
        if token in self._options:
            return (token, None, False)
        if token == "-":
            return _OPERAND
        parts = token.partition("=")
        spelling = parts[0]
        equals = parts[1]
        attached = parts[2]
        if equals and spelling in self._options:
            return (spelling, attached, True)
        if token.startswith("--"):
            if self.allow_abbrev:
                matches = []
                for option in self._options:
                    if option.startswith(spelling):
                        matches.append(option)
                if len(matches) == 1:
                    return (matches[0], attached if equals else None, bool(equals))
                if matches:
                    return matches
        elif token[:2] in self._options:
            return (token[:2], token[2:], False)
        if not self._has_negative_option and _looks_negative(token):
            return _OPERAND
        if " " in token:
            return _OPERAND
        return None

    def _consume_option(self, argv, kinds, index, extras, namespace, seen, memberships):
        option = kinds[index]
        if option is None:
            extras.append(argv[index])
            return index + 1
        if isinstance(option, list):
            raise ArgumentError(None, "ambiguous option: " + argv[index]
                                + " could match " + ", ".join(option))

        spelling = option[0]
        attached = option[1]
        equals = option[2]
        offset = 0
        length = 0 if attached is None else len(attached)
        pending = []
        stop = index + 1
        # Resolve the whole short cluster before applying any of its actions.
        # An unknown suffix is an extra, while malformed syntax aborts the cluster.
        while True:
            action = self._options[spelling]
            if attached is None:
                values = []
                if action.nargs != 0:
                    if stop < len(argv) and kinds[stop] is _OPERAND:
                        values.append(argv[stop])
                        stop += 1
                    elif action.nargs is None:
                        raise ArgumentError(action, "expected one argument")
                pending.append((action, values))
                break
            if action.nargs != 0:
                value = attached if offset == 0 else attached[offset:]
                pending.append((action, [value]))
                break
            if spelling.startswith("--") or equals or offset == length or attached[offset] == "-":
                raise ArgumentError(action, "ignored explicit argument " + repr(attached[offset:]))

            pending.append((action, []))
            spelling = "-" + attached[offset]
            if spelling not in self._options:
                extras.append("-" + attached[offset:])
                break
            offset += 1
            if offset == length:
                attached = None
            else:
                equals = attached[offset] == "="
                if equals:
                    offset += 1

        for action_values in pending:
            self._take(action_values[0], action_values[1], namespace, seen, memberships)
        return stop

    def _take(self, action, tokens, namespace, seen, memberships=None):
        if action is self._help_action:
            self.print_help()
            self.exit()
            return
        index = action._index
        value = action._value(tokens)
        if not self._exclusive_groups or action.option_strings or tokens:
            seen[index] = True
            if memberships is not None:
                membership = memberships.get(index)
                if membership is not None:
                    for other in membership[1]:
                        if other is not action and seen.get(other._index, False):
                            raise ArgumentError(action, "not allowed with argument " + other._name())
        elif index not in seen:
            # The action ran, but a zero-value flag can lose its option
            # strings during a callback and cease to count for its group.
            seen[index] = False
        setattr(namespace, action.dest, value)

    def _consume_positionals(self, positionals, argv, kinds, start, end, positional,
                             namespace, seen, extras):
        # Match the entire span before converters can mutate action metadata.
        pending = []
        command_index = None
        while positional < len(positionals):
            action = positionals[positional]
            stop = start
            if stop < end and kinds[stop] is _DELIMITER:
                stop += 1
            if action.nargs is _PARSER:
                if stop < end:
                    # The child classifies the tail afresh, including its own '--'.
                    command_index = stop
                    positional += 1
                    start = len(argv)
                break
            if stop < end:
                if action.nargs in ("*", "+"):
                    stop = end
                else:
                    stop += 1
                    if stop < end and kinds[stop] is _DELIMITER:
                        stop += 1
            elif action.nargs in (None, "+") or (start == end and end != len(argv)):
                break

            values = []
            for index in range(start, stop):
                if kinds[index] is not _DELIMITER:
                    values.append(argv[index])
            pending.append((action, values))
            positional += 1
            start = stop
        for action_values in pending:
            self._take(action_values[0], action_values[1], namespace, seen)
        if command_index is not None:
            seen[self._subparsers._index] = True
            self._subparsers._parse_command(argv, command_index, namespace, extras)
        return start, positional

    def parse_args(self, args=None, namespace=None):
        """Parse args, or the current script arguments when args is None."""
        return _parse(self, args, namespace, allow_extras=False)

    def parse_known_args(self, args=None, namespace=None):
        """Return the populated namespace and the list of unrecognized arguments."""
        return _parse(self, args, namespace, allow_extras=True)

    def _parse_args(self, argv, namespace):
        # Converters may register new options. Conflict membership is fixed for
        # this parse, while required groups are checked against the final schema.
        memberships = self._exclusive_memberships() if self._exclusive_groups else None
        kinds = []
        after_delimiter = False
        for token in argv:
            if after_delimiter:
                kinds.append(_OPERAND)
            elif token == "--":
                kinds.append(_DELIMITER)
                after_delimiter = True
            else:
                kinds.append(self._classify(token))

        positionals = self._positionals[:]
        # Keys track processed actions for defaults and individual requirements.
        # Group checks use the value to distinguish explicit use.
        seen = {}
        extras = []
        index = 0
        positional = 0
        while index < len(argv):
            if kinds[index] is _OPERAND or kinds[index] is _DELIMITER:
                end = index + 1
                while end < len(argv) and (kinds[end] is _OPERAND
                                          or kinds[end] is _DELIMITER):
                    end += 1
                consumed = self._consume_positionals(
                    positionals, argv, kinds, index, end, positional, namespace, seen, extras)
                index = consumed[0]
                positional = consumed[1]
                if index < end:
                    extras.extend(argv[index:end])
                    index = end
            else:
                index = self._consume_option(argv, kinds, index, extras,
                                             namespace, seen, memberships)
        self._consume_positionals(positionals, argv, kinds, index, index, positional,
                                  namespace, seen, extras)

        required = []
        for action in self._actions:
            if action._index in seen:
                continue
            if action.required:
                required.append(action._name())
            elif (isinstance(action.default, str) and hasattr(namespace, action.dest)
                  and getattr(namespace, action.dest) is action.default):
                dest = action.dest
                value = action._convert(action.default)
                setattr(namespace, dest, value)
        if required:
            raise ArgumentError(None, "the following arguments are required: "
                                + ", ".join(required))
        if not self._exclusive_groups:
            return extras
        for group in self._exclusive_groups:
            if not group.required:
                continue
            for action in group._actions:
                if seen.get(action._index, False):
                    break
            else:
                names = []
                for action in group._actions:
                    names.append(action._name())
                raise ArgumentError(None, "one of the arguments "
                                    + " ".join(names) + " is required")
        return extras
