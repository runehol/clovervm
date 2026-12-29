# Python test set -- os module
#
# Portions adapted from CPython's Lib/test/test_os.py
# at CPython v3.14.5.
# Additional cases adapted from CPython's Lib/test/test_posixpath.py
# at CPython v3.15.2.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

import os
import stat
import tempfile
from _io import FileIO


def assert_pair(pair, first, second):
    assert pair[0] == first
    assert pair[1] == second


def assert_splitroot(path, root, tail):
    parts = os.path.splitroot(path)
    assert parts == ("", root, tail)
    assert parts[0] + parts[1] + parts[2] == path


assert os.name == "posix"
assert os.curdir == "."
assert os.pardir == ".."
assert os.sep == "/"
assert os.pathsep == ":"
assert os.linesep == "\n"
assert os.defpath == "/bin:/usr/bin"
assert os.extsep == "."
assert os.altsep is None
assert os.devnull == "/dev/null"
assert os.path.join("a", "b", "c") == "a/b/c"
assert os.path.join("a", "/b", "c") == "/b/c"
assert os.path.split("a/b.txt")[0] == "a"
assert os.path.split("a/b.txt")[1] == "b.txt"
assert_pair(os.path.split("plain"), "", "plain")
assert_pair(os.path.split("/tmp/"), "/tmp", "")
assert_pair(os.path.split("/"), "/", "")
assert_pair(os.path.split("///"), "///", "")
assert_pair(os.path.split("//tmp//name"), "//tmp", "name")
assert_pair(os.path.splitdrive("/tmp/name"), "", "/tmp/name")
assert_splitroot("", "", "")
assert_splitroot("a//../b/", "", "a//../b/")
assert_splitroot("/", "/", "")
assert_splitroot("//", "//", "")
assert_splitroot("///", "/", "//")
assert_splitroot("/a//./", "/", "a//./")
assert_splitroot("//é/字/", "//", "é/字/")
assert_splitroot("///a//b/", "/", "//a//b/")
assert_splitroot("////a", "/", "///a")
try:
    os.path.splitroot(None)
    assert False
except TypeError:
    pass
try:
    os.path.splitroot(path="/a")
    assert False
except TypeError:
    pass
assert_pair(os.path.splitext("plain"), "plain", "")
assert_pair(os.path.splitext("plain.txt"), "plain", ".txt")
assert_pair(os.path.splitext(".profile"), ".profile", "")
assert_pair(os.path.splitext("/tmp/archive.tar.gz"), "/tmp/archive.tar", ".gz")
assert_pair(os.path.splitext("/tmp/name."), "/tmp/name", ".")
assert os.path.dirname("/tmp/name") == "/tmp"
assert os.path.basename("/tmp/name") == "name"
assert os.path.normpath("") == "."
assert os.path.normpath(".//a/./b/../c") == "a/c"
assert os.path.normpath("/a//b/..") == "/a"
assert os.path.normpath("//a//b") == "//a/b"
assert os.path.normpath("a/../../b") == "../b"
assert os.path.commonprefix(("/usr/lib", "/usr/local")) == "/usr/l"
assert os.path.commonprefix(("alpha", "beta")) == ""
assert os.path.commonpath(("a/b", "a/c")) == "a"
assert os.path.commonpath(("a", "b")) == ""
assert os.path.commonpath(("/a/b", "/a/c")) == "/a"
assert os.path.commonpath(("a/../b", "b/c")) == ""
assert os.path.commonpath(("a/..", "a/../b")) == "a/.."
assert os.path.commonpath(("a/./b", "a//c")) == "a"
assert os.path.commonpath(("/a/../b", "/b/c")) == "/"
assert os.path.commonpath((".", "./")) == ""
assert os.path.commonpath(("//a//b/", "/a/c")) == "/a"
assert os.path.relpath("/a/b", "/a/c") == "../b"
assert os.path.relpath("/a/b", "/a/b") == "."
assert os.path.relpath("a/b", ".") == "a/b"
assert os.path.relpath("/a/../b/c", "/b/d/..") == "c"
assert os.path.relpath("a/../b/c", "b/d/..") == "c"

try:
    os.path.commonpath(("a", "/a"))
    mixed_commonpath_raised = False
except ValueError:
    mixed_commonpath_raised = True
assert mixed_commonpath_raised

try:
    os.path.relpath("")
    empty_relpath_raised = False
except ValueError:
    empty_relpath_raised = True
assert empty_relpath_raised

cwd = os.getcwd()
assert len(cwd) > 0
assert os.access(cwd, os.F_OK)
assert os.stat(cwd)[0] > 0
assert os.stat(cwd)[1] >= 0
assert os.lstat(cwd)[1] == os.stat(cwd)[1]
assert os.lstat(cwd)[0] > 0
assert os.path.exists(cwd)
assert os.path.lexists(cwd)
assert os.path.isdir(cwd)
assert not os.path.isfile(cwd)
assert not os.path.islink(cwd)
assert os.path.isabs(cwd)
assert os.path.abspath("stdlib").startswith(cwd)
assert os.path.samefile(cwd, ".")
assert os.path.samestat(os.stat(cwd), os.stat("."))
assert os.path.ismount("/")
assert not os.path.exists("stdlib/not-present")
assert not os.path.lexists("stdlib/not-present")

entries = os.listdir(".")
found_stdlib = False
for entry in entries:
    if entry == "stdlib":
        found_stdlib = True
assert found_stdlib

assert os.getpid() > 0
assert os.getppid() > 0
assert os.getuid() >= 0
assert os.geteuid() >= 0
assert os.getgid() >= 0
assert os.getegid() >= 0

assert len(os.strerror(2)) > 0
assert os.system("true") == 0

key = "CLOVERVM_OS_TEST_VALUE"
os.unsetenv(key)
assert os.getenv(key) is None
os.putenv(key, "present")
assert os.getenv(key) == "present"
assert os.path.expandvars("$CLOVERVM_OS_TEST_VALUE/path") == "present/path"
assert os.path.expandvars("${CLOVERVM_OS_TEST_VALUE}/path") == "present/path"
os.unsetenv(key)
assert os.getenv(key) is None
assert os.path.expandvars("$CLOVERVM_OS_TEST_VALUE/path") == "$CLOVERVM_OS_TEST_VALUE/path"
assert os.path.expandvars("${CLOVERVM_OS_TEST_VALUE}/path") == "${CLOVERVM_OS_TEST_VALUE}/path"
assert os.path.expandvars("$") == "$"
assert os.path.expandvars("${") == "${"

home_key = "HOME"
os.putenv(home_key, "/tmp/clover-home")
assert os.path.expanduser("~") == "/tmp/clover-home"
assert os.path.expanduser("~/work") == "/tmp/clover-home/work"
assert os.path.expanduser("~nosuchuser/work") == "~nosuchuser/work"
assert os.path.expandvars("$HOME/work") == "/tmp/clover-home/work"

for home in ("/", "", "///"):
    os.putenv(home_key, home)
    assert os.path.expanduser("~") == "/"
    assert os.path.expanduser("~/") == "/"
    assert os.path.expanduser("~/work") == "/work"
    assert os.path.expanduser("~nosuchuser/work") == "~nosuchuser/work"
    assert os.path.expanduser("relative/path") == "relative/path"
os.putenv(home_key, "/tmp/clover-home///")
assert os.path.expanduser("~") == "/tmp/clover-home"
assert os.path.expanduser("~/work") == "/tmp/clover-home/work"
os.putenv(home_key, "/tmp/clover-home")

def check_makedirs_race(base, tail, parent_is_file, exist_ok):
    parent = os.path.join(base, "race")
    target = os.path.join(parent, tail)
    mkdir = os.mkdir

    def competing_mkdir(path, mode=511):
        if path == parent:
            if parent_is_file:
                with FileIO(path, "w"):
                    pass
            else:
                mkdir(path, 456)  # 0o710
        return mkdir(path, mode)

    os.mkdir = competing_mkdir
    try:
        if parent_is_file:
            expected_error = FileExistsError if tail == "." else NotADirectoryError
            try:
                os.makedirs(target, 448, exist_ok=exist_ok)
                assert False
            except expected_error as error:
                assert error.filename == (parent if tail == "." else target)
            assert os.path.isfile(parent)
        else:
            assert os.makedirs(target, 448, exist_ok=exist_ok) is None
            assert stat.S_IMODE(os.stat(parent)[0]) == 456
            if tail != ".":
                assert stat.S_IMODE(os.stat(target)[0]) == 448
    finally:
        os.mkdir = mkdir
        if os.path.isfile(parent):
            os.unlink(parent)
        elif os.path.isdir(parent):
            if tail != "." and os.path.isdir(target):
                os.rmdir(target)
            os.rmdir(parent)


def check_makedirs():
    leaf_mode = 448  # 0o700
    ancestor_mode = 488  # 0o750
    existing_mode = 456  # 0o710
    saved_umask = os.umask(23)  # 0o027
    try:
        base = tempfile.mkdtemp(prefix="clover-makedirs-")
        existing = os.path.join(base, "existing")
        parent = os.path.join(existing, "parent")
        child = os.path.join(parent, "child")
        leaf = os.path.join(child, "leaf")
        slashed = os.path.join(child, "slashed") + "/"
        dot_parent = os.path.join(base, "dot-parent")
        dot_path = os.path.join(dot_parent, ".")
        blocked = os.path.join(base, "blocked")
        try:
            os.mkdir(existing, existing_mode)
            os.makedirs(leaf, leaf_mode)
            os.makedirs(slashed, leaf_mode)
            assert stat.S_IMODE(os.stat(existing)[0]) == existing_mode
            for ancestor in (parent, child):
                assert stat.S_IMODE(os.stat(ancestor)[0]) == ancestor_mode
            assert stat.S_IMODE(os.stat(leaf)[0]) == leaf_mode
            assert stat.S_IMODE(os.stat(slashed)[0]) == leaf_mode

            os.makedirs(leaf, mode=511, exist_ok=True)
            assert stat.S_IMODE(os.stat(leaf)[0]) == leaf_mode
            try:
                os.makedirs(leaf)
                assert False
            except FileExistsError as error:
                assert error.filename == leaf

            assert os.makedirs(dot_path, leaf_mode) is None
            assert stat.S_IMODE(os.stat(dot_parent)[0]) == ancestor_mode
            try:
                os.makedirs(dot_path)
                assert False
            except FileExistsError as error:
                assert error.filename == dot_path
            assert os.makedirs(dot_path, leaf_mode, exist_ok=True) is None
            assert stat.S_IMODE(os.stat(dot_parent)[0]) == ancestor_mode

            with FileIO(blocked, "w"):
                pass
            try:
                os.makedirs(blocked, exist_ok=True)
                assert False
            except FileExistsError as error:
                assert error.filename == blocked

            missing = os.path.join(blocked, "missing")
            try:
                os.makedirs(os.path.join(missing, "leaf"), exist_ok=True)
                assert False
            except NotADirectoryError as error:
                assert error.filename == missing

            for exist_ok in (False, True):
                check_makedirs_race(base, "leaf", False, exist_ok)
                check_makedirs_race(base, "leaf", True, exist_ok)
                check_makedirs_race(base, ".", False, exist_ok)
                # A terminal dot still requires the competing entry to be a directory.
                check_makedirs_race(base, ".", True, exist_ok)
        finally:
            if os.path.isfile(blocked):
                os.unlink(blocked)
            for directory in (slashed, leaf, child, parent, existing, dot_parent, base):
                if os.path.isdir(directory):
                    os.rmdir(directory)
    finally:
        os.umask(saved_umask)


check_makedirs()
