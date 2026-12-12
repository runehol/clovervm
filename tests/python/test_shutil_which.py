import io
import os
import shutil


def write_file(path, mode):
    with io.FileIO(path, "wb") as stream:
        assert stream.write(b"fixture") == 7
    os.chmod(path, mode)


def set_path(value):
    # CPython reads its environment mapping. CloverVM exposes the POSIX calls.
    if hasattr(os, "environ"):
        if value is None:
            os.environ.pop("PATH", None)
        else:
            os.environ["PATH"] = value
    elif value is None:
        os.unsetenv("PATH")
    else:
        os.putenv("PATH", value)


def unavailable_confstr(name):
    raise ValueError(name)


def check_environment():
    original_path = os.getenv("PATH")
    original_defpath = os.defpath
    has_confstr = hasattr(os, "confstr")
    if has_confstr:
        original_confstr = os.confstr
    try:
        os.defpath = "b"
        if has_confstr:
            os.confstr = unavailable_confstr
        set_path("a:b")
        assert shutil.which("tool") == "a/tool"
        assert shutil.which("tool", path="b:a") == "b/tool"
        assert shutil.which("tool", path="") is None
        set_path("")
        assert shutil.which("tool") is None
        set_path(":")
        assert shutil.which("tool") == "tool"
        set_path(None)
        assert shutil.which("tool") == "b/tool"
    finally:
        set_path(original_path)
        os.defpath = original_defpath
        if has_confstr:
            os.confstr = original_confstr


def check_stat_failure():
    original_stat = os.stat

    def denied_stat(path):
        if path == "dirs/tool":
            raise PermissionError(path)
        return original_stat(path)

    assert os.access("dirs/tool", os.F_OK)
    os.stat = denied_stat
    try:
        assert shutil.which("tool", mode=os.F_OK, path="dirs:a") == "a/tool"
    finally:
        os.stat = original_stat


original_dir = os.getcwd()
fixture = os.path.join(original_dir, "clover-shutil-which-" + str(os.getpid()))
executable = 448  # 0o700
read_write = 384  # 0o600
os.mkdir(fixture, executable)
try:
    os.chdir(fixture)
    os.mkdir("a", executable)
    os.mkdir("b", executable)
    os.mkdir("dirs", executable)
    os.mkdir("dirs/tool", executable)
    write_file("tool", executable)
    write_file("a/tool", executable)
    write_file("b/tool", executable)
    write_file("a/plain", read_write)
    write_file("b/plain", executable)

    assert shutil.which("./tool", path="") == "./tool"
    assert shutil.which("a//tool", path="b") == "a/tool"
    assert shutil.which("./b/../a/tool", path="") == "./b/../a/tool"
    absolute_tool = os.path.join(fixture, "a", "tool")
    assert shutil.which(absolute_tool, path="b") == absolute_tool
    assert shutil.which("missing/tool", path="a") is None

    assert shutil.which(cmd="tool", path="a:b") == "a/tool"
    assert shutil.which("tool", path="b:a") == "b/tool"
    assert shutil.which("tool", path="./a//") == "./a//tool"
    assert shutil.which("tool", path="missing") is None
    assert shutil.which("tool", path=":b") == "tool"
    assert shutil.which("tool", path="b:") == "b/tool"
    assert shutil.which("tool", path="missing:") == "tool"
    assert shutil.which("", path="a") is None

    assert shutil.which("tool", path="dirs:a") == "a/tool"
    assert shutil.which("tool", os.F_OK, "dirs") is None
    assert shutil.which("dirs/tool", os.F_OK, "") is None
    assert shutil.which("plain", path="a") is None
    assert shutil.which("plain", path="a:b") == "b/plain"
    assert shutil.which("plain", mode=os.F_OK, path="a:b") == "a/plain"
    assert shutil.which("plain", mode=os.R_OK | os.W_OK, path="a") == "a/plain"

    assert shutil.which("a/tool\x00suffix") is None
    assert shutil.which("tool\x00suffix", path="a") is None
    assert shutil.which("tool", path="a\x00suffix:b") == "b/tool"
    check_stat_failure()
    check_environment()
finally:
    os.chdir(original_dir)
    for name in ("tool", "a/tool", "b/tool", "a/plain", "b/plain"):
        try:
            os.unlink(os.path.join(fixture, name))
        except FileNotFoundError:
            pass
    for name in ("dirs/tool", "dirs", "a", "b"):
        directory = os.path.join(fixture, name)
        if os.path.isdir(directory):
            os.rmdir(directory)
    os.rmdir(fixture)
