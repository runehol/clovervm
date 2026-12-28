"""Read stored and deflated members of single-disk ZIP archives."""

from _zlib import _inflate_raw_bounded
from binascii import crc32 as _crc32
from io import FileIO as _FileIO
from io import open as _open
from struct import Struct as _Struct
import zlib

__all__ = ["BadZipFile", "ZipFile", "ZipInfo", "ZIP_STORED", "ZIP_DEFLATED", "is_zipfile"]

ZIP_STORED = 0
ZIP_DEFLATED = 8

_END = _Struct("<4s4H2IH")
_CENTRAL = _Struct("<4s6H3I5H2I")
_LOCAL = _Struct("<4s5H3I2H")
_EXTRA = _Struct("<HH")
_ZIP64_LOCATOR = _Struct("<4sIQI")
_ZIP64_END_HEADER = _Struct("<4sQ")
_END_SIGNATURE = b"PK\x05\x06"
_CENTRAL_SIGNATURE = b"PK\x01\x02"
_LOCAL_SIGNATURE = b"PK\x03\x04"
_ZIP64_END_MIN_SIZE = 56
_MAX_COMMENT = 65535
_ZIP64_DISK = 65535
_ZIP64_VALUE = 2**32 - 1
_UTF8_NAME = 1 << 11
_ENCRYPTED = 1
_UNSUPPORTED_FLAGS = (1 << 5) | (1 << 6) | (1 << 13)  # Patching and enhanced encryption.
_READ_CHUNK = 65536

# CP437 maps bytes below 128 to ASCII.
_CP437_HIGH = (
    "\u00c7\u00fc\u00e9\u00e2\u00e4\u00e0\u00e5\u00e7\u00ea\u00eb\u00e8\u00ef\u00ee\u00ec\u00c4\u00c5" +
    "\u00c9\u00e6\u00c6\u00f4\u00f6\u00f2\u00fb\u00f9\u00ff\u00d6\u00dc\u00a2\u00a3\u00a5\u20a7\u0192" +
    "\u00e1\u00ed\u00f3\u00fa\u00f1\u00d1\u00aa\u00ba\u00bf\u2310\u00ac\u00bd\u00bc\u00a1\u00ab\u00bb" +
    "\u2591\u2592\u2593\u2502\u2524\u2561\u2562\u2556\u2555\u2563\u2551\u2557\u255d\u255c\u255b\u2510" +
    "\u2514\u2534\u252c\u251c\u2500\u253c\u255e\u255f\u255a\u2554\u2569\u2566\u2560\u2550\u256c\u2567" +
    "\u2568\u2564\u2565\u2559\u2558\u2552\u2553\u256b\u256a\u2518\u250c\u2588\u2584\u258c\u2590\u2580" +
    "\u03b1\u00df\u0393\u03c0\u03a3\u03c3\u00b5\u03c4\u03a6\u0398\u03a9\u03b4\u221e\u03c6\u03b5\u2229" +
    "\u2261\u00b1\u2265\u2264\u2320\u2321\u00f7\u2248\u00b0\u2219\u00b7\u221a\u207f\u00b2\u25a0\u00a0"
)


class BadZipFile(Exception):
    """The archive or member is malformed."""


def _read_exact(stream, size, *, allow_eof=False):
    if size == 0:
        return b""
    # FileIO can return short reads and reserves the whole requested size
    # up front. Keep individual requests bounded.
    parts = []
    while size:
        requested = min(size, _READ_CHUNK)
        part = stream.read(requested)
        if not isinstance(part, bytes):
            raise TypeError("ZIP streams must return bytes from read()")
        part_size = bytes.__len__(part)
        if part_size == 0:
            if allow_eof:
                return None
            raise BadZipFile("Truncated ZIP archive")
        if part_size > requested:
            raise ValueError("ZIP stream returned more bytes than requested")
        if not parts and part_size == size:
            if part.__class__ is bytes:
                return part
            return bytes.__getitem__(part, slice(None))
        parts.append(part)
        size -= part_size
    return b"".join(parts)


def _find_end_record(stream, *, allow_eof=False):
    stream.seek(0, 2)
    end = stream.tell()
    if end < _END.size:
        return None
    record_offset = end - _END.size
    stream.seek(record_offset)
    record = _read_exact(stream, _END.size, allow_eof=allow_eof)
    if record is None:
        return None
    fields = _END.unpack(record)
    if fields[0] == _END_SIGNATURE and fields[7] == 0:
        return record_offset, fields

    tail_start = max(0, end - _END.size - _MAX_COMMENT)
    stream.seek(tail_start)
    tail = _read_exact(stream, end - tail_start, allow_eof=allow_eof)
    if tail is None:
        return None
    # The comment can itself contain the signature. Require a complete record
    # whose comment accounts for the rest of the file.
    search_end = len(tail)
    while True:
        pos = tail.rfind(_END_SIGNATURE, 0, search_end)
        if pos < 0:
            return None
        if len(tail) - pos >= _END.size:
            fields = _END.unpack_from(tail, pos)
            if fields[7] == len(tail) - pos - _END.size:
                return tail_start + pos, fields
        search_end = pos


def _check_zipfile(stream):
    try:
        # EOF is a negative probe even if the stream shrank after seek/tell.
        record = _find_end_record(stream, allow_eof=True)
        if record is None:
            return False
        record_offset = record[0]
        fields = record[1]
        size = fields[5]
        if fields[4] == 0 and size == 0 and fields[6] == 0:
            return True
        if fields[1] != fields[2]:
            return False
        stream.seek(record_offset - size)
        if size < _CENTRAL.size:
            return False
        header = _read_exact(stream, _CENTRAL.size, allow_eof=True)
        return header is not None and header[:4] == _CENTRAL_SIGNATURE
    except OSError:
        # A borrowed stream still gets a chance to restore its position.
        return False


def is_zipfile(filename):
    """Recognize a ZIP archive from a string path or seekable binary stream."""
    result = False
    try:
        if hasattr(filename, "read"):
            position = filename.tell()
            result = _check_zipfile(filename)
            filename.seek(position)
        elif isinstance(filename, str):
            with _open(filename, "rb") as stream:
                result = _check_zipfile(stream)
        else:
            raise TypeError("is_zipfile() requires a string path or seekable binary stream")
    except OSError:
        # Restore or close may fail after the result has been computed.
        pass
    except BadZipFile:
        pass
    return result


def _has_zip64_end(stream, end_offset):
    locator_offset = end_offset - _ZIP64_LOCATOR.size
    last_possible_end = locator_offset - _ZIP64_END_MIN_SIZE
    if last_possible_end < 0:
        return False
    stream.seek(locator_offset)
    locator = _ZIP64_LOCATOR.unpack(_read_exact(stream, _ZIP64_LOCATOR.size))
    if locator[0] != b"PK\x06\x07" or locator[3] == 0 or locator[2] > last_possible_end:
        return False
    # With a prefix the reported offset may be relative to the archive. Also
    # recognize the fixed-size end record immediately before the locator.
    for offset in (locator[2], last_possible_end):
        stream.seek(offset)
        header = _ZIP64_END_HEADER.unpack(_read_exact(stream, _ZIP64_END_HEADER.size))
        if header[0] == b"PK\x06\x06" and (
            header[1] == locator_offset - offset - _ZIP64_END_HEADER.size
        ):
            return True
    return False


def _directory_location(stream):
    record = _find_end_record(stream)
    if record is None:
        raise BadZipFile("End of central directory not found")
    record_offset = record[0]
    fields = record[1]
    count = fields[4]
    size = fields[5]
    offset = fields[6]
    if (size == _ZIP64_VALUE or offset == _ZIP64_VALUE or
        _has_zip64_end(stream, record_offset)):
        raise NotImplementedError("ZIP64 archives are not supported")
    if fields[1] or fields[2] or fields[3] != count:
        raise BadZipFile("Multi-disk ZIP archives are not supported")

    start = record_offset - size
    prefix = start - offset
    if prefix < 0 or count * _CENTRAL.size > size:
        raise BadZipFile("Invalid central directory bounds")
    return start, record_offset, prefix, count


def _decode_name(raw_name, flags):
    if flags & _UTF8_NAME:
        return raw_name.decode("utf-8")
    name = raw_name.decode("latin-1")
    if name.isascii():
        return name
    chars = []
    for byte in raw_name:
        chars.append(chr(byte) if byte < 128 else _CP437_HIGH[byte - 128])
    return "".join(chars)


class ZipInfo:
    """Mutable metadata describing a ZIP member."""

    def __init__(self, filename="NoName", date_time=(1980, 1, 1, 0, 0, 0)):
        self.orig_filename = filename
        nul = filename.find("\x00")
        self.filename = filename if nul < 0 else filename[:nul]
        self.date_time = date_time
        if date_time[0] < 1980:
            raise ValueError("ZIP does not support timestamps before 1980")

        self.compress_type = ZIP_STORED
        self.compress_level = None
        self.comment = b""
        self.extra = b""
        self.create_system = 3  # POSIX
        self.create_version = 20
        self.extract_version = 20
        self.reserved = 0
        self.flag_bits = 0
        self.volume = 0
        self.internal_attr = 0
        self.external_attr = 0
        self.compress_size = 0
        self.file_size = 0

    def is_dir(self):
        """Return whether the member name has a trailing slash."""
        return bool(self.filename.endswith("/"))


def _make_info(header, name, extra, comment, entry):
    dos_time = header[5]
    dos_date = header[6]
    date_time = (1980 + (dos_date >> 9), (dos_date >> 5) & 15, dos_date & 31,
                 dos_time >> 11, (dos_time >> 5) & 63, (dos_time & 31) * 2)
    info = ZipInfo(name, date_time)
    info.create_system = header[1] >> 8
    info.create_version = header[1] & 255
    info.extract_version = header[2] & 255
    info.reserved = header[2] >> 8
    info.flag_bits = entry.flags
    info.compress_type = entry.method
    info.CRC = entry.crc
    info.compress_size = entry.compressed_size
    info.file_size = entry.size
    info.volume = header[13]
    info.internal_attr = header[14]
    info.external_attr = header[15]
    info.header_offset = entry.offset
    info.extra = extra
    info.comment = comment
    return info


class _Entry:
    def __init__(self, raw_name, flags, method, crc, compressed_size, size, offset):
        # The read path uses these validated fields independently of ZipInfo.
        self.raw_name = raw_name
        self.flags = flags
        self.method = method
        self.crc = crc
        self.compressed_size = compressed_size
        self.size = size
        self.offset = offset
        self.limit = 0


def _local_offset(entry):
    return entry.offset


def _check_extra_fields(extra):
    size = len(extra)
    position = 0
    while size - position >= _EXTRA.size:
        header = _EXTRA.unpack_from(extra, position)
        position += _EXTRA.size + header[1]
        if position > size:
            raise BadZipFile("Truncated ZIP extra field")


def _read_directory(stream):
    location = _directory_location(stream)
    start = location[0]
    end = location[1]
    prefix = location[2]
    count = location[3]
    infos = []
    entries = []
    by_name = {}
    cursor = start
    offsets_in_order = True
    stream.seek(start)
    for _ in range(count):
        if end - cursor < _CENTRAL.size:
            raise BadZipFile("Truncated central directory")
        header = _CENTRAL.unpack(_read_exact(stream, _CENTRAL.size))
        if header[0] != _CENTRAL_SIGNATURE:
            raise BadZipFile("Invalid central directory signature")
        name_length = header[10]
        extra_length = header[11]
        comment_length = header[12]
        cursor += _CENTRAL.size + name_length + extra_length + comment_length
        if cursor > end:
            raise BadZipFile("Truncated central directory entry")
        if (header[2] & 255) > 63:
            raise NotImplementedError("Unsupported ZIP extraction version")
        flags = header[3]
        method = header[4]
        crc = header[7]
        compressed_size = header[8]
        size = header[9]
        disk = header[13]
        offset = header[16]
        if (compressed_size == _ZIP64_VALUE or size == _ZIP64_VALUE or
            offset == _ZIP64_VALUE or disk == _ZIP64_DISK):
            raise NotImplementedError("ZIP64 entries are not supported")
        if disk:
            raise BadZipFile("Multi-disk ZIP entries are not supported")
        raw_name = _read_exact(stream, name_length)
        extra = _read_exact(stream, extra_length)
        _check_extra_fields(extra)
        comment = _read_exact(stream, comment_length)
        name = _decode_name(raw_name, flags)
        entry = _Entry(raw_name, flags, method, crc, compressed_size, size,
                       prefix + offset)
        info = _make_info(header, name, extra, comment, entry)
        entry.info = info
        if entries and entry.offset < entries[-1].offset:
            offsets_in_order = False
        infos.append(info)
        entries.append(entry)
        by_name[info.filename] = entry
    if cursor != end:
        raise BadZipFile("Central directory size does not match its entry count")

    # Directory order and physical order can differ. Bound each local record
    # by the next header, including records hidden by duplicate names.
    limit = start
    if offsets_in_order:
        entries.reverse()
    else:
        entries.sort(key=_local_offset, reverse=True)
    for entry in entries:
        if limit - entry.offset < _LOCAL.size:
            raise BadZipFile("Overlapping or out-of-bounds ZIP entries")
        entry.limit = limit
        limit = entry.offset
    return infos, by_name


def _read_entry(stream, entry):
    if entry.flags & _UNSUPPORTED_FLAGS:
        raise NotImplementedError("Unsupported ZIP entry flags")
    if entry.flags & _ENCRYPTED:
        raise RuntimeError("Encrypted ZIP entries are not supported")
    if entry.method != ZIP_STORED and entry.method != ZIP_DEFLATED:
        raise NotImplementedError("Unsupported ZIP compression method")
    stream.seek(entry.offset)
    header = _LOCAL.unpack(_read_exact(stream, _LOCAL.size))
    if header[0] != _LOCAL_SIGNATURE:
        raise BadZipFile("Invalid local ZIP header signature")
    if header[2] != entry.flags or header[3] != entry.method:
        raise BadZipFile("Local and central ZIP headers disagree")
    name_length = header[9]
    data_offset = entry.offset + _LOCAL.size + name_length + header[10]
    if data_offset + entry.compressed_size > entry.limit:
        raise BadZipFile("Overlapping or out-of-bounds ZIP payload")
    if _read_exact(stream, name_length) != entry.raw_name:
        raise BadZipFile("Local and central ZIP filenames disagree")

    # Use the central sizes and CRC. Local fields may be placeholders for a
    # data descriptor or use a ZIP64 extra even in an ordinary directory.
    if entry.method == ZIP_STORED and entry.compressed_size != entry.size:
        raise BadZipFile("Stored ZIP entry has inconsistent sizes")
    stream.seek(data_offset)
    data = _read_exact(stream, entry.compressed_size)
    if entry.method == ZIP_DEFLATED:
        result = _inflate_raw_bounded(data, entry.size)
        if not isinstance(result, tuple):
            try:
                zlib._result(result, "decompressing")
            except zlib.error:
                raise BadZipFile("Invalid deflated ZIP payload")
        data = result[0]
        if result[1] != entry.compressed_size:
            raise BadZipFile("Trailing data in deflated ZIP payload")
    if len(data) != entry.size:
        raise BadZipFile("ZIP entry size does not match")
    if _crc32(data) != entry.crc:
        raise BadZipFile("ZIP entry CRC does not match")
    return data


class ZipFile:
    """Read an archive from a string path or a seekable binary stream.

    Close path-backed archives explicitly or with a context manager.
    """

    _stream = None
    _initializing = False

    def __init__(self, file, mode="r"):
        if self._initializing:
            raise ValueError("ZIP archive initialization is already in progress")
        if self._stream is not None:
            raise ValueError("Close the ZIP archive before reinitializing it")
        self._initializing = True
        owns_stream = False
        stream = None
        try:
            if mode != "r":
                if mode == "w" or mode == "x" or mode == "a":
                    raise NotImplementedError("ZIP archive writing is not supported")
                raise ValueError("Invalid ZIP archive mode")
            owns_stream = isinstance(file, str)
            stream = _FileIO(file, "rb") if owns_stream else file
            directory = _read_directory(stream)
            self._infos = directory[0]
            self._by_name = directory[1]
            self._owns_stream = owns_stream
            self._stream = stream
        except BaseException:
            if owns_stream and stream is not None:
                stream.close()
            raise
        finally:
            self._initializing = False

    def namelist(self):
        """Return member names in central-directory order."""
        names = []
        for info in self._infos:
            names.append(info.filename)
        return names

    def infolist(self):
        """Return the archive's list of ZipInfo objects in directory order."""
        return self._infos

    def getinfo(self, name):
        """Return the ZipInfo object indexed under the member name."""
        entry = self._by_name.get(name)
        if entry is None:
            raise KeyError("There is no item named " + repr(name) + " in the archive")
        return entry.info

    def read(self, name):
        """Read and validate the member with the given name."""
        if self._stream is None:
            raise ValueError("ZIP archive is closed")
        if not isinstance(name, str):
            raise TypeError("ZIP member name must be a string")
        return _read_entry(self._stream, self._by_name[name])

    def close(self):
        stream = self._stream
        self._stream = None
        if stream is not None and self._owns_stream:
            stream.close()

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc_value, traceback):
        self.close()
