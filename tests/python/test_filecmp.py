import filecmp
import io
import os
import stat
import tempfile


def write_file(path, data):
    with io.FileIO(path, "wb") as stream:
        assert stream.write(data) == len(data)


def check_cache(left, right, prefix):
    real_stat = os.stat
    mtimes = {}

    def controlled_stat(path):
        info = list(real_stat(path))
        info[stat.ST_MTIME] = mtimes.get(path, 1700000000.25)
        return info

    os.stat = controlled_stat
    try:
        assert filecmp.cmp(left, right)
        assert not filecmp.cmp(left, right, shallow=False)
        write_file(right, prefix + b"x")
        assert not filecmp.cmp(left, right, False)
        assert filecmp.cmp(right, left, False)
        assert filecmp.clear_cache() is None
        assert filecmp.cmp(left, right, False)
        write_file(right, prefix + b"y")
        mtimes[right] = 1700000000.5
        assert not filecmp.cmp(left, right)
    finally:
        os.stat = real_stat
        filecmp.clear_cache()


root = tempfile.mkdtemp()
left_dir = os.path.join(root, "left")
right_dir = os.path.join(root, "right")
os.mkdir(left_dir)
os.mkdir(right_dir)
try:
    left = os.path.join(left_dir, "data")
    right = os.path.join(right_dir, "data")
    prefix = bytes(8192)
    write_file(left, prefix + b"x")
    write_file(right, prefix + b"y")
    assert filecmp.cmp(f1=left, f2=left)
    check_cache(left, right, prefix)

    for directory in (left_dir, right_dir):
        write_file(os.path.join(directory, "empty"), b"")
        os.mkdir(os.path.join(directory, "folder"))
    write_file(os.path.join(left_dir, "short"), b"x")
    write_file(os.path.join(right_dir, "short"), b"xx")
    assert filecmp.cmpfiles(
        a=left_dir,
        b=right_dir,
        common=("folder", "empty", "missing", "data", "empty", "short", "data\x00bad"),
        shallow=False,
    ) == (["empty", "empty"], ["folder", "data", "short"], ["missing", "data\x00bad"])

    try:
        filecmp.cmp(left_dir, os.path.join(right_dir, "missing"))
        assert False
    except FileNotFoundError:
        pass
    try:
        filecmp.cmp(left, right + "\x00bad")
        assert False
    except ValueError:
        pass
    try:
        filecmp.cmpfiles(left_dir, right_dir, [None])
        assert False
    except TypeError:
        pass
finally:
    filecmp.clear_cache()
    for directory in (left_dir, right_dir):
        for name in os.listdir(directory):
            path = os.path.join(directory, name)
            if os.path.isdir(path):
                os.rmdir(path)
            else:
                os.unlink(path)
        os.rmdir(directory)
    os.rmdir(root)
