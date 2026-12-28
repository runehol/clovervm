import struct
import zipfile
import zlib
from binascii import crc32
from io import BytesIO, FileIO
from tempfile import NamedTemporaryFile


UTF8_NAME = 1 << 11
ZIP64_SIZE = 2**32 - 1


def raises(expected, function, *args, **kwargs):
    try:
        function(*args, **kwargs)
    except expected:
        return
    assert False, "expected an exception"


def member(name, data, method=0, flags=0, local_extra=b"", local_zip64=False):
    compressed = zlib.compress(data, wbits=-15) if method == 8 else data
    crc = crc32(data)
    local_crc = crc
    local_compressed = len(compressed)
    local_size = len(data)
    descriptor = b""
    if flags & 8:
        local_crc = 0
        local_compressed = 0
        local_size = 0
        descriptor = struct.pack("<4sIII", b"PK\x07\x08", crc, len(compressed), len(data))
    if local_zip64:
        local_compressed = ZIP64_SIZE
        local_size = ZIP64_SIZE
        local_extra = struct.pack("<HHQQ", 1, 16, len(data), len(compressed))
    local = struct.pack("<4s5H3I2H", b"PK\x03\x04", 45 if local_zip64 else 20,
                        flags, method, 0, 0, local_crc, local_compressed,
                        local_size, len(name), len(local_extra))
    return local + name + local_extra + compressed + descriptor, (
        name, flags, method, crc, len(compressed), len(data)
    )


def archive(members, order=None, comment=b"", prefix=b"", extra=b"", member_comment=b""):
    locals = []
    directory = []
    offset = 0
    for member_data in members:
        local = member_data[0]
        fields = member_data[1]
        name = fields[0]
        directory.append(
            struct.pack("<4s6H3I5H2I", b"PK\x01\x02", 20, 20, fields[1], fields[2],
                        0, 0, fields[3], fields[4], fields[5], len(name), len(extra),
                        len(member_comment), 0, 0, 0, offset) + name + extra + member_comment
        )
        locals.append(local)
        offset += len(local)
    if order is not None:
        ordered = []
        for i in order:
            ordered.append(directory[i])
        directory = ordered
    central = b"".join(directory)
    count = len(directory)
    end = struct.pack("<4s4H2IH", b"PK\x05\x06", 0, 0, count, count,
                      len(central), offset, len(comment))
    return prefix + b"".join(locals) + central + end + comment


def patch(data, offset, replacement):
    return data[:offset] + replacement + data[offset + len(replacement):]


class ShortReads(BytesIO):
    def read(self, size=-1):
        return BytesIO.read(self, min(size, 13))


class BytesWithHooks(bytes):
    def __len__(self):
        raise AssertionError("overridden byte length")

    def decode(self, *args):
        raise AssertionError("overridden byte decoding")


class SubclassReads(BytesIO):
    def read(self, size=-1):
        return BytesWithHooks(BytesIO.read(self, size))


class ReentrantSeek(BytesIO):
    entered = False

    def seek(self, offset, whence=0):
        if not self.entered:
            self.entered = True
            raises(ValueError, self.reader.__init__, "bad")
        return BytesIO.seek(self, offset, whence)


def test_index_and_ownership():
    result = archive(
        [member(b"same", b"one"), member(b"r\x82sum\x82", b"CP437"),
         member(b"caf\xc3\xa9", b"deflated", 8, UTF8_NAME | 8),
         member(b"same", b"last"), member(b"dir/", b""),
         member(b"empty-deflate", b"", 8),
         member(b"local64", b"local only", local_zip64=True)],
        order=[4, 0, 2, 1, 3, 5, 6],
        comment=b"ends with a fake PK\x05\x06 signature", prefix=b"launcher",
        member_comment=b"a comment longer than a short read",
    )
    stream = ShortReads(result)
    stream.seek(2)
    names = ["dir/", "same", "caf\u00e9", "r\u00e9sum\u00e9", "same",
             "empty-deflate", "local64"]
    with zipfile.ZipFile(file=stream, mode="r") as reader:
        actual = reader.namelist()
        assert actual == names
        actual.clear()
        assert reader.namelist() == names
        assert reader.getinfo("same").comment == b"a comment longer than a short read"
        assert reader.read(name="same") == b"last"
        assert reader.read("caf\u00e9") == b"deflated"
        assert reader.read("r\u00e9sum\u00e9") == b"CP437"
        assert reader.read("dir/") == b""
        assert reader.read("empty-deflate") == b""
        assert reader.read("local64") == b"local only"
        raises(KeyError, reader.read, "missing")
        raises(TypeError, reader.read, b"same")
    assert reader.namelist() == names
    raises(ValueError, reader.read, "same")
    reader.close()
    assert not stream.closed
    assert zipfile.ZipFile(BytesIO(archive([]))).namelist() == []
    with zipfile.ZipFile(SubclassReads(archive([member(b"x", b"subclass")]))) as reader:
        assert reader.namelist() == ["x"]
        assert reader.read("x") == b"subclass"
    raises(ValueError, zipfile.ZipFile, stream, "rb")
    raises(NotImplementedError, zipfile.ZipFile, stream, "w")

    with NamedTemporaryFile(buffering=0) as file:
        assert file.write(result) == len(result)
        with zipfile.ZipFile(file.name) as reader:
            assert reader.read("same") == b"last"
        with FileIO(file.name, "rb") as raw:
            with zipfile.ZipFile(raw) as reader:
                assert reader.read("dir/") == b""
            assert not raw.closed


def test_zipinfo_directory_index():
    prefix = b"launcher"
    extra = b"\xfe\xca\x01\x00\xff"
    comment = b"\x00\xfe"
    first = member(b"same", b"first physical", 8, flags=8)
    second = member(b"same", b"second physical")
    folder = member(b"dir/", b"")
    nul_name = member(b"caf\xc3\xa9\x00raw", b"raw", flags=UTF8_NAME)
    result = archive([first, second, folder, nul_name], order=[2, 1, 0, 3],
                     prefix=prefix, extra=extra, member_comment=comment)
    # Give the first physical entry nonzero central metadata and no local
    # timestamp, so the test distinguishes the two records.
    central = result.index(b"PK\x01\x02")
    stride = 46 + len(b"same") + len(extra) + len(comment)
    target = central + 2 * stride
    result = patch(result, target + 4, struct.pack("<HH", (7 << 8) | 45, (42 << 8) | 20))
    dos_time = (23 << 11) | (59 << 5) | 29
    dos_date = ((2026 - 1980) << 9) | (12 << 5) | 27
    result = patch(result, target + 12, struct.pack("<HH", dos_time, dos_date))
    internal_attr = 4660
    external_attr = 4275878552
    result = patch(result, target + 36, struct.pack("<HI", internal_attr, external_attr))

    stream = BytesIO(result)
    with zipfile.ZipFile(stream) as reader:
        position = stream.tell()
        infos = reader.infolist()
        expected_names = ["dir/", "same", "same", "caf\u00e9"]
        assert len(infos) == len(expected_names)
        for index in range(len(infos)):
            assert infos[index].filename == expected_names[index]
        assert reader.infolist() is infos
        assert infos[0].is_dir()
        assert infos[1] is not infos[2]
        info = reader.getinfo(name="same")
        assert info is infos[2]
        assert info.__class__ is zipfile.ZipInfo
        assert not info.is_dir()
        assert info.orig_filename == "same"
        assert infos[3].orig_filename == "caf\u00e9\x00raw"
        assert info.date_time == (2026, 12, 27, 23, 59, 58)
        assert info.comment == comment and info.extra == extra
        assert info.create_system == 7 and info.create_version == 45
        assert info.extract_version == 20 and info.reserved == 42
        assert info.internal_attr == internal_attr and info.external_attr == external_attr
        assert info.flag_bits == 8 and info.volume == 0
        assert info.compress_type == zipfile.ZIP_DEFLATED and info.compress_level is None
        assert info.header_offset == len(prefix)
        assert info.CRC == first[1][3]
        assert info.compress_size == first[1][4] and info.file_size == first[1][5]
        assert stream.tell() == position
        assert reader.read("same") == b"first physical"
        raises(KeyError, reader.getinfo, "missing")
        raises(KeyError, reader.getinfo, b"same")
        raises(TypeError, reader.getinfo, [])
        raises(TypeError, reader.getinfo)
        raises(TypeError, reader.infolist, "extra")
        info.filename = "renamed"
        info.comment = b"changed"
        infos.reverse()
        assert reader.namelist() == ["caf\u00e9", "renamed", "same", "dir/"]
        assert reader.getinfo("same") is info
        raises(KeyError, reader.getinfo, "renamed")

    assert reader.infolist() is infos
    assert reader.getinfo("same") is info and info.comment == b"changed"
    raises(KeyError, reader.getinfo, "missing")
    raises(ValueError, reader.read, "same")
    with zipfile.ZipFile(BytesIO(archive([]))) as empty:
        assert empty.infolist() == []

    assert "ZipInfo" in zipfile.__all__
    default = zipfile.ZipInfo()
    assert default.filename == "NoName" and default.date_time == (1980, 1, 1, 0, 0, 0)
    direct = zipfile.ZipInfo(filename="folder/\x00raw", date_time=(2000, 1, 2, 3, 4, 6))
    assert direct.is_dir() and direct.orig_filename == "folder/\x00raw"
    assert direct.date_time == (2000, 1, 2, 3, 4, 6)
    raises(ValueError, zipfile.ZipInfo, "old", (1979, 1, 1, 0, 0, 0))

    class TruthyFilename(str):
        def endswith(self, suffix):
            assert suffix == "/"
            return 21

    direct.filename = TruthyFilename("folder/")
    assert direct.is_dir() is True


def test_zipinfo_edits_leave_read_records_private():
    result = archive([member(b"x", b"payload", 8), member(b"y", b"other")])
    with zipfile.ZipFile(BytesIO(result)) as reader:
        info = reader.getinfo("x")
        info.orig_filename = "y"
        info.header_offset = reader.getinfo("y").header_offset
        info.compress_size = ZIP64_SIZE
        info.file_size = ZIP64_SIZE
        info.flag_bits = 1
        info.compress_type = zipfile.ZIP_STORED
        info.CRC = 0
        reader.infolist().clear()
        assert reader.namelist() == []
        assert reader.getinfo("x") is info
        raises(KeyError, reader.getinfo, ("missing", "tuple"))
        assert reader.read("x") == b"payload"

    central = result.index(b"PK\x01\x02")
    wrong_crc = patch(result, central + 16, bytes(4))
    with zipfile.ZipFile(BytesIO(wrong_crc)) as reader:
        reader.getinfo("x").CRC = crc32(b"payload")
        raises(zipfile.BadZipFile, reader.read, "x")


def test_owned_cleanup():
    stream = BytesIO(archive([]))
    malformed = BytesIO(b"bad")
    original = zipfile._FileIO

    def open_stream(path, mode):
        assert mode == "rb"
        return stream if path == "good" else malformed

    zipfile._FileIO = open_stream
    try:
        reader = zipfile.ZipFile("good")
        assert not stream.closed
        raises(ValueError, reader.__init__, "bad")
        assert not stream.closed
        assert not malformed.closed
        reader.close()
        assert stream.closed
        borrowed = ReentrantSeek(archive([]))
        borrowed.reader = reader
        reader.__init__(borrowed)
        assert borrowed.entered
        assert reader.namelist() == []
        reader.close()
        assert not borrowed.closed
        assert not malformed.closed
        raises(zipfile.BadZipFile, zipfile.ZipFile, "bad")
        assert malformed.closed
    finally:
        zipfile._FileIO = original


def test_is_zipfile():
    data = archive([member(b"x", b"ok")], prefix=b"launcher", comment=b"comment")
    central = data.index(b"PK\x01\x02")
    end = data.index(b"PK\x05\x06")
    bad_count = patch(data, end + 8, b"\x02\0\x02\0")
    raises(zipfile.BadZipFile, zipfile.ZipFile, BytesIO(bad_count))
    for case in (
        (data, True), (archive([]), True), (bad_count, True),
        (archive([], comment=b"fake PK\x05\x06"), True),
        (b"bad", False), (data + b"junk", False),
        (patch(data, central, b"xxxx"), False),
        (patch(data, end + 4, b"\x01\0"), False),
    ):
        stream = BytesIO(case[0])
        stream.seek(2)
        assert zipfile.is_zipfile(filename=stream) is case[1]
        assert stream.tell() == 2
        assert not stream.closed
    assert zipfile.is_zipfile(ShortReads(data)) is True
    bad_start = patch(data, end + 12, struct.pack("<I", end + 1))
    raises(ValueError, zipfile.is_zipfile, BytesIO(bad_start))

    with NamedTemporaryFile(buffering=0) as file:
        path = file.name
        assert zipfile.is_zipfile(path) is False
        assert file.write(data) == len(data)
        assert zipfile.is_zipfile(path) is True
        with FileIO(path, "rb") as stream:
            stream.seek(2)
            assert zipfile.is_zipfile(stream) is True
            assert stream.tell() == 2
            assert not stream.closed
    assert zipfile.is_zipfile(path) is False
    raises(ValueError, zipfile.is_zipfile, "\x00")
    raises(ValueError, zipfile.is_zipfile, stream)
    raises(TypeError, zipfile.is_zipfile, object())
    raises(TypeError, zipfile.is_zipfile)
    raises(TypeError, zipfile.is_zipfile, path, path)


class ProbeStream(BytesIO):
    read_error = None
    restore_error = None
    close_error = None
    truncate_at = None

    def read(self, size=-1):
        if self.read_error is not None:
            raise self.read_error
        if self.truncate_at is not None and self.tell() == self.truncate_at:
            self.truncate(self.truncate_at)
        return BytesIO.read(self, size)

    def seek(self, offset, whence=0):
        if offset == 2 and whence == 0 and self.restore_error is not None:
            raise self.restore_error
        return BytesIO.seek(self, offset, whence)

    def close(self):
        BytesIO.close(self)
        if self.close_error is not None:
            raise self.close_error


def test_is_zipfile_error_precedence():
    data = archive([], prefix=b"launcher")
    stream = ProbeStream(data)
    stream.seek(2)
    stream.read_error = OSError("probe read failed")
    assert zipfile.is_zipfile(stream) is False
    assert stream.tell() == 2
    stream.read_error = zipfile.BadZipFile("probe callback failed")
    assert zipfile.is_zipfile(stream) is False
    assert stream.tell() != 2
    stream.seek(2)
    stream.read_error = TypeError("probe callback failed")
    raises(TypeError, zipfile.is_zipfile, stream)
    assert stream.tell() != 2
    stream.seek(2)
    stream.read_error = None
    stream.restore_error = OSError("restore failed")
    assert zipfile.is_zipfile(stream) is True
    assert stream.tell() != 2
    BytesIO.seek(stream, 2)
    stream.restore_error = ValueError("restore rejected")
    raises(ValueError, zipfile.is_zipfile, stream)
    assert not stream.closed

    opened = [None]

    def open_stream(path, mode):
        assert path == "probe.zip"
        assert mode == "rb"
        return opened[0]

    original = zipfile._open
    zipfile._open = open_stream
    try:
        for case in ((data, True), (b"bad", False)):
            opened[0] = ProbeStream(case[0])
            assert zipfile.is_zipfile("probe.zip") is case[1]
            assert opened[0].closed
        opened[0] = ProbeStream(data)
        opened[0].close_error = OSError("close failed")
        assert zipfile.is_zipfile("probe.zip") is True
        assert opened[0].closed
        opened[0] = ProbeStream(data)
        opened[0].read_error = TypeError("probe callback failed")
        raises(TypeError, zipfile.is_zipfile, "probe.zip")
        assert opened[0].closed
        opened[0] = ProbeStream(data)
        opened[0].read_error = TypeError("probe callback failed")
        opened[0].close_error = OSError("close failed")
        assert zipfile.is_zipfile("probe.zip") is False
        assert opened[0].closed
    finally:
        zipfile._open = original


def test_is_zipfile_cursor_on_eof():
    members = [member(b"x", b"ok")]
    data = archive(members)
    end = data.index(b"PK\x05\x06")
    central = data.index(b"PK\x01\x02")
    for case in ((data, end), (archive(members, comment=b"comment"), 0), (data, central)):
        stream = ProbeStream(case[0])
        stream.seek(2)
        stream.truncate_at = case[1]
        assert zipfile.is_zipfile(stream) is False
        assert stream.tell() == 2
        assert not stream.closed

    stream = ProbeStream(data)
    stream.truncate_at = end
    raises(zipfile.BadZipFile, zipfile.ZipFile, stream)


def test_bad_directory():
    bad_zip = zipfile.BadZipFile
    data = archive([member(b"x", b"ok")])
    central = data.index(b"PK\x01\x02")
    end = len(data) - 22
    for bad in (
        b"", data[:-1], data + b"junk", patch(data, central, b"xxxx"),
        patch(data, central + 28, b"\xff\xff"),
        patch(data, end + 8, b"\x02\0\x02\0"),
        patch(data, end + 12, struct.pack("<I", end + 1)),
        patch(data, central + 42, struct.pack("<I", central)),
        patch(data, end + 4, b"\x01\0"),
        patch(data, central + 34, b"\x01\0"),
        archive([member(b"x", b"ok")], extra=b"\xef\xbe\x03\0"),
    ):
        stream = BytesIO(bad)
        raises(bad_zip, zipfile.ZipFile, stream)
        assert not stream.closed
    raises(UnicodeDecodeError, zipfile.ZipFile,
           BytesIO(archive([member(b"\xff", b"", flags=UTF8_NAME)])))
    raises(NotImplementedError, zipfile.ZipFile,
           BytesIO(patch(data, central + 6, b"\x40\0")))

    with_comment = archive([member(b"x", b"ok")], member_comment=b"comment")
    stream = ProbeStream(with_comment)
    stream.truncate_at = with_comment.index(b"comment")
    raises(bad_zip, zipfile.ZipFile, stream)
    assert not stream.closed

    with zipfile.ZipFile(BytesIO(archive(
        [member(b"x", b"ok"), member(b"y", b"next")], extra=b"\xef\xbe\x01\0a",
        member_comment=b"PK\x06\x07" + bytes(16),
    ))) as reader:
        assert reader.read("x") == b"ok"
        assert reader.read("y") == b"next"
    zip64_end = struct.pack("<4sQ2H2I4Q", b"PK\x06\x06", 44, 45, 45,
                            0, 0, 1, 1, end - central, central)
    zip64_locator = struct.pack("<4sIQI", b"PK\x06\x07", 0, end, 1)
    for zip64 in (
        patch(data, central + 24, b"\xff\xff\xff\xff"),
        patch(data, end + 16, b"\xff\xff\xff\xff"),
        data[:end] + zip64_end + zip64_locator + data[end:],
        b"prefix" + data[:end] + zip64_end + zip64_locator + data[end:],
    ):
        raises(NotImplementedError, zipfile.ZipFile, BytesIO(zip64))


def test_bad_member():
    bad_zip = zipfile.BadZipFile
    data = archive([member(b"x", b"ok"), member(b"y", b"neighbor")])
    central = data.index(b"PK\x01\x02")
    second = data.index(b"PK\x01\x02", central + 4)
    shared_header = patch(data, second + 42, bytes(4))
    raises(bad_zip, zipfile.ZipFile, BytesIO(shared_header))
    for bad in (
        patch(data, 0, b"xxxx"), patch(data, 30, b"z"),
        patch(data, 8, b"\x08\0"),
        patch(data, 28, b"\xff\xff"),
        patch(data, central + 16, bytes(4)),
        patch(data, central + 24, struct.pack("<I", 3)),
        patch(data, central + 20, struct.pack("<II", 3, 3)),
    ):
        with zipfile.ZipFile(BytesIO(bad)) as reader:
            raises(bad_zip, reader.read, "x")
            assert reader.read("y") == b"neighbor"

    nul_name = archive([member(b"x\x00raw", b"original")])
    with zipfile.ZipFile(BytesIO(nul_name)) as reader:
        assert reader.namelist() == ["x"]
        assert reader.read("x") == b"original"
    with zipfile.ZipFile(BytesIO(patch(nul_name, 32, b"R"))) as reader:
        raises(bad_zip, reader.read, "x")

    for unsupported in ((12, 0, NotImplementedError), (0, 1, RuntimeError),
                        (0, 1 << 6, NotImplementedError)):
        method = unsupported[0]
        flags = unsupported[1]
        error = unsupported[2]
        with zipfile.ZipFile(BytesIO(archive([member(b"x", b"ok", method, flags)]))) as reader:
            assert reader.namelist() == ["x"]
            raises(error, reader.read, "x")


def test_deflate_bounds():
    # A full output window may still be followed by a block with no output.
    raw = b"\x00\x01\x00\xfe\xffa\x01\x00\x00\xff\xff"
    entry = member(b"x", b"a", 8)
    local = patch(entry[0][:31], 18, struct.pack("<I", len(raw))) + raw
    fields = entry[1]
    exact = archive([(local, fields[:4] + (len(raw), fields[5]))])
    with zipfile.ZipFile(BytesIO(exact)) as reader:
        assert reader.read("x") == b"a"

    payload = bytes(16501)
    entry = member(b"x", payload, 8)
    local = entry[0]
    fields = entry[1]
    valid = archive([(local, fields)])
    with zipfile.ZipFile(BytesIO(valid)) as reader:
        assert reader.read("x") == payload
    compressed = fields[4]
    size = fields[5]
    for broken in (
        (local, 0, compressed), (local, size - 1, compressed),
        (local, size + 1, compressed), (local[:-1], size, compressed - 1),
        (local + b"junk", size, compressed + 4),
        (patch(local, 31, b"\xff"), size, compressed),
    ):
        bad = archive([(broken[0], fields[:4] + (broken[2], broken[1]))])
        with zipfile.ZipFile(BytesIO(bad)) as reader:
            raises(zipfile.BadZipFile, reader.read, "x")


test_index_and_ownership()
test_zipinfo_directory_index()
test_zipinfo_edits_leave_read_records_private()
test_owned_cleanup()
test_is_zipfile()
test_is_zipfile_error_precedence()
test_is_zipfile_cursor_on_eof()
test_bad_directory()
test_bad_member()
test_deflate_bounds()
