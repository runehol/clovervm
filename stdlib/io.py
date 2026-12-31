"""Binary file I/O, buffered streams, and text streams.

Owning streams must be closed explicitly or with a with statement.
Abandonment does not close them.
"""

from _io import IOBase, RawIOBase, BufferedIOBase, FileIO, UnsupportedOperation
from _io import BufferedReader, BufferedWriter, DEFAULT_BUFFER_SIZE

from _textio import TextIOBase, TextIOWrapper, open
from _stringio import StringIO
from _bytesio import BytesIO

__all__ = ["IOBase", "RawIOBase", "BufferedIOBase", "FileIO", "UnsupportedOperation",
           "BufferedReader", "BufferedWriter", "DEFAULT_BUFFER_SIZE", "TextIOBase",
           "TextIOWrapper", "StringIO", "BytesIO", "open"]
