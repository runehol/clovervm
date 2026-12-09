"""Binary file I/O, buffered streams, and text streams.

Builtin open is not yet implemented. Owning streams must be closed explicitly
or with a with statement; abandonment does not close them.
"""

from _io import IOBase, RawIOBase, BufferedIOBase, FileIO, UnsupportedOperation
from _io import BufferedReader, BufferedWriter, DEFAULT_BUFFER_SIZE

from _textio import TextIOBase, TextIOWrapper
from _stringio import StringIO

__all__ = ["IOBase", "RawIOBase", "BufferedIOBase", "FileIO", "UnsupportedOperation",
           "BufferedReader", "BufferedWriter", "DEFAULT_BUFFER_SIZE", "TextIOBase",
           "TextIOWrapper", "StringIO"]
