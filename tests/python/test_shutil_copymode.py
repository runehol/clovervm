import io
import os
import shutil
import stat


def raises(expected, function, *args, **kwargs):
    try:
        function(*args, **kwargs)
    except expected as error:
        return error
    assert False


def write(path, data):
    with io.FileIO(path, "wb") as stream:
        assert stream.write(data) == len(data)


def read(path):
    with io.FileIO(path, "rb") as stream:
        return stream.readall()


fixture = "clover-shutil-mode-" + str(os.getpid())
src = fixture + "/src"
dst = fixture + "/dst"
missing = fixture + "/missing"
old_mode = 416  # 0o640
os.mkdir(fixture, 448)  # 0o700
try:
    write(src, b"source")
    write(dst, b"destination")
    os.chmod(src, 1001)  # 0o1751 includes the sticky bit.
    os.chmod(dst, old_mode)
    assert shutil.copymode(dst=dst, src=src) is None
    assert stat.S_IMODE(os.stat(dst)[stat.ST_MODE]) == stat.S_IMODE(os.stat(src)[stat.ST_MODE])
    assert shutil.copymode(src, src, follow_symlinks=False) is None
    assert read(src) == b"source" and read(dst) == b"destination"

    error = raises(FileNotFoundError, shutil.copymode, missing, dst)
    assert error.filename == missing
    error = raises(FileNotFoundError, shutil.copymode, src, missing)
    assert error.filename == missing and not os.path.exists(missing)
    error = raises(FileNotFoundError, shutil.copymode, missing, dst + "\x00tail")
    assert error.filename == missing
    raises(ValueError, shutil.copymode, src + "\x00tail", dst, follow_symlinks=False)
    raises(ValueError, shutil.copymode, src, dst + "\x00tail", follow_symlinks=False)
    raises(TypeError, shutil.copymode, None, dst)
    raises(TypeError, shutil.copymode, src)
    raises(TypeError, shutil.copymode, src, dst, False)
    raises(TypeError, shutil.copymode, src, dst, follow_links=False)
finally:
    for path in (src, dst):
        try:
            os.unlink(path)
        except FileNotFoundError:
            pass
    os.rmdir(fixture)
