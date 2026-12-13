"""Shell-style lexing, string splitting and quoting.

Both POSIX and non-POSIX modes are supported. The configurable shlex class
reads strings and explicit text streams lazily. Default stdin and source
inclusion are outside this subset.
split accepts strings and explicit readable text streams.
join accepts iterables supported by the VM; string iteration is not yet available.
"""
# Scanner semantics and quoting adapted from CPython Lib/shlex.py, v3.14.5.
# Configurable lexer behavior adapted from the same file at v3.14.10.
# Original module by Eric S. Raymond; POSIX support by Gustavo Niemeyer.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

from builtins import __clover_runtime_type__ as _runtime_type


__all__ = ["shlex", "split", "quote", "join"]

_wordchars = "abcdfeghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_"
_posix_wordchars = "ßàáâãäåæçèéêëìíîïðñòóôõöøùúûüýþÿÀÁÃÄÅÆÇÈÉÊËÌÍÎÏÐÑÒÓÔÕÖØÙÚÛÜÝÞ"

_safe_chars = (
    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
    + "0123456789_@%+=:,./-"
)


def split(s, comments=False, posix=True):
    """Split a string or text stream using shell-like syntax."""
    if s is None:
        raise ValueError("s argument must not be None")
    if not isinstance(s, str):
        lexer = shlex(s, posix=posix)
        lexer.whitespace_split = True
        if not comments:
            lexer.commenters = ""
        return list(lexer)

    result = []
    token = []
    started = False
    state = " "
    escaped_state = "a"
    idx = 0
    # Like StringIO(s), scan the payload without subclass length/index overrides.
    length = str.__len__(s)
    while idx < length:
        ch = str.__getitem__(s, idx)
        idx += 1
        if state == "\\":
            # Inside double quotes, only quote and backslash lose the escape.
            if escaped_state == '"' and ch != '"' and ch != "\\":
                token.append("\\")
            token.append(ch)
            state = escaped_state
        elif state == "'" or state == '"':
            if ch == state:
                if posix:
                    state = "a"
                else:
                    token.append(ch)
                    result.append("".join(token))
                    token = []
                    started = False
                    state = " "
            elif posix and ch == "\\" and state == '"':
                escaped_state = state
                state = "\\"
            else:
                token.append(ch)
        elif ch in " \t\r\n":
            if started:
                result.append("".join(token))
                token = []
                started = False
            state = " "
        elif comments and ch == "#":
            # StringIO.readline() consumes through LF, not through bare CR.
            while idx < length and str.__getitem__(s, idx) != "\n":
                idx += 1
            if idx < length:
                idx += 1
            if posix:
                if started:
                    result.append("".join(token))
                    token = []
                    started = False
                state = " "
            # Non-POSIX comments leave word state intact, even across LF.
        elif posix and ch == "\\":
            started = True
            escaped_state = "a"
            state = "\\"
        elif (ch == "'" or ch == '"') and (posix or state == " "):
            started = True
            state = ch
            if not posix:
                token.append(ch)
        else:
            started = True
            token.append(ch)
            state = "a"

    if state == "\\":
        raise ValueError("No escaped character")
    if state == "'" or state == '"':
        raise ValueError("No closing quotation")
    if started:
        result.append("".join(token))
    return result


class shlex:
    """Read shell-like tokens lazily from a string or readable text stream."""

    def __init__(self, instream=None, infile=None, posix=False, punctuation_chars=False):
        if instream is None:
            raise TypeError("instream must be a string or text stream")
        self.infile = infile
        self.posix = posix
        self.eof = None if posix else ""
        self.lineno = 1
        self.commenters = "#"
        self.whitespace = " \t\r\n"
        self.whitespace_split = False
        self.quotes = "'\""
        self.escape = "\\"
        self.escapedquotes = '"'
        if isinstance(instream, str):
            self._text = instream
            self._length = len(instream)
            self.instream = None
        else:
            self._text = None
            self._length = 0
            self.instream = instream
        self._state = " "
        self._partial = None
        self._error = None
        self._cursor = 0
        self._pushback = []
        self._lookahead = ""
        self._stream_token_is_eof = None

        if not punctuation_chars:
            punctuation_chars = ""
        elif punctuation_chars is True:
            punctuation_chars = "();<>|&"
        elif not isinstance(punctuation_chars, str):
            raise TypeError("punctuation_chars must be a string or bool")
        self._punctuation_chars = punctuation_chars

        wordchars = _wordchars + _posix_wordchars if posix else _wordchars
        if punctuation_chars:
            wordchars += "~-./*?="
            kept = []
            for index in range(len(wordchars)):
                ch = wordchars[index]
                if ch not in punctuation_chars:
                    kept.append(ch)
            wordchars = "".join(kept)
        self.wordchars = wordchars

    @property
    def punctuation_chars(self):
        return self._punctuation_chars

    def push_token(self, tok):
        """Return tok before scanning any more input."""
        self._pushback.append(tok)

    def get_token(self):
        """Pop a pending token or scan the next token."""
        if self._pushback:
            return self._pushback.pop()
        return self._read_token()

    def _read_token(self):
        if self._error is not None:
            raise ValueError(self._error)

        text = self._text
        stream_backed = text is None or self.instream is not None
        length = self._length
        cursor = self._cursor
        ch = self._lookahead
        self._lookahead = ""
        posix = self.posix
        punctuation_chars = self.punctuation_chars
        wordchars = self.wordchars
        whitespace = self.whitespace
        commenters = self.commenters
        quotes = self.quotes
        escape_chars = self.escape
        escapedquotes = self.escapedquotes
        whitespace_split = self.whitespace_split

        # A failing stream callback leaves the word and scanner state available
        # for the next pull. Quoted and escaped_state are local to each pull.
        token = self._partial if self._partial is not None else []
        state = self._state
        escaped_state = " "
        quoted = False

        while True:
            if not ch:
                if stream_backed:
                    try:
                        ch = self.instream.read(1)
                    except BaseException:
                        self._state = state
                        self._partial = token
                        raise
                    # The reader can change the syntax for the character it returns.
                    posix = self.posix
                    wordchars = self.wordchars
                    whitespace = self.whitespace
                    commenters = self.commenters
                    quotes = self.quotes
                    escape_chars = self.escape
                    escapedquotes = self.escapedquotes
                    whitespace_split = self.whitespace_split
                elif cursor < length:
                    ch = text[cursor]
                    cursor += 1
                else:
                    break
            if ch == "\n":
                self.lineno += 1

            # Even after terminal EOF, CPython reads before checking state.
            # Stop at EOF even if the callback removed the active syntax marker.
            if state is None or not ch:
                break

            if state != " " and state in quotes:
                quoted = True
                if ch == state:
                    if not posix:
                        token.append(ch)
                        break
                    state = "a"
                elif posix and ch in escape_chars and state in escapedquotes:
                    escaped_state = state
                    state = ch
                else:
                    token.append(ch)
            elif state != " " and state in escape_chars:
                # Inside quotes, preserve escapes before other characters.
                if escaped_state in quotes and ch != escaped_state and ch != state:
                    token.append(state)
                token.append(ch)
                state = escaped_state
            elif stream_backed and state != "a" and state != " " and state != "c":
                # A callback can remove the active quote or escape character.
                ch = ""
                continue
            elif ch in whitespace:
                state = " "
                if token or (posix and quoted):
                    break
            elif ch in commenters:
                if stream_backed:
                    try:
                        self.instream.readline()
                    except BaseException:
                        self._state = state
                        self._partial = token
                        raise
                    posix = self.posix
                else:
                    # StringIO.readline() consumes through LF, including after a CR.
                    newline = text.find("\n", cursor)
                    cursor = length if newline == -1 else newline + 1
                self.lineno += 1
                if posix and state != " ":
                    state = " "
                    if token or quoted:
                        break
            elif state == "c":
                if ch not in punctuation_chars:
                    self._lookahead = ch
                    break
                token.append(ch)
            elif state == "a":
                if posix and ch in quotes:
                    state = ch
                elif posix and ch in escape_chars:
                    escaped_state = "a"
                    state = ch
                elif (ch in wordchars or ch in quotes
                      or (whitespace_split and ch not in punctuation_chars)):
                    token.append(ch)
                else:
                    state = " "
                    if punctuation_chars:
                        # Reclassify this character with the next pull's settings.
                        if not (token or (posix and quoted)):
                            continue
                        self._lookahead = ch
                    else:
                        self._pushback.append(ch)
                    if token or (posix and quoted):
                        break
            elif posix and ch in escape_chars:
                escaped_state = "a"
                state = ch
            elif ch in wordchars:
                token = [ch]
                state = "a"
            elif ch in punctuation_chars:
                token = [ch]
                state = "c"
            elif ch in quotes:
                state = ch
                if not posix:
                    token = [ch]
            else:
                token = [ch]
                if not whitespace_split:
                    break
                state = "a"
            ch = ""

        self._cursor = cursor
        # A boundary leaves ch set. Diagnose unfinished syntax only at EOF.
        if not ch and state is not None and state != " ":
            error = None
            if state in quotes:
                error = "No closing quotation"
            elif state in escape_chars:
                error = "No escaped character"
            if error is not None:
                if not stream_backed:
                    self._error = error
                else:
                    self._state = state
                    self._partial = token
                raise ValueError(error)
        if stream_backed:
            self._partial = None
            self._state = None if not ch or state is None else " "
            self._stream_token_is_eof = not (token or (posix and quoted))
        if token or (posix and quoted):
            return "".join(token)
        if stream_backed:
            return None if posix else ""
        return self.eof

    def __iter__(self):
        return self

    def __next__(self):
        self._stream_token_is_eof = None
        get_token = self.get_token
        token = get_token()
        stream_eof = self._stream_token_is_eof
        eof = bool(token == self.eof)
        # An override can translate the scanner's token or EOF value.
        if stream_eof is not None and stream_eof is not eof:
            if getattr(get_token, "__func__", None) is shlex.get_token:
                eof = stream_eof
        if eof:
            raise StopIteration
        return token


def quote(s):
    """Return a shell-escaped version of a string."""
    if not s:
        return "''"
    if not isinstance(s, str):
        raise TypeError("expected string object, got " + repr(_runtime_type(s).__name__))
    # Inspect the payload: subclass length/index overrides can hide metacharacters.
    length = str.__len__(s)
    idx = 0
    while idx < length:
        if str.__getitem__(s, idx) not in _safe_chars:
            return "'" + s.replace("'", "'\"'\"'") + "'"
        idx += 1
    return s


def join(split_command):
    """Return a shell-escaped string from an iterable of arguments."""
    quoted = []
    for arg in split_command:
        quoted.append(quote(arg))
    return " ".join(quoted)
