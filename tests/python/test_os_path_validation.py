import _os
import os
import tempfile


def expect_nul_error(message, operation, *args):
    try:
        operation(*args)
        assert False
    except ValueError as error:
        assert str(error) == message


class PathText(str):
    def __str__(self):
        assert False


cwd = os.getcwd()
directory = tempfile.mkdtemp()
try:
    empty = os.path.join(directory, "empty")
    os.mkdir(empty)
    filename = "caf\u00e9"
    source = os.path.join(directory, filename)
    with open(source, "wb"):
        pass
    destination = os.path.join(directory, "destination")
    missing = os.path.join(directory, "missing")
    mode_before = os.stat(source)[0]

    for operation in (os.listdir, os.stat, os.lstat, os.chdir):
        message = operation.__name__ + ": embedded null character in path"
        expect_nul_error(message, operation, directory + "\x00suffix")
        expect_nul_error(message, operation, missing + "\x00")
    expect_nul_error("stat: embedded null character in path", os.stat,
                     PathText(source + "\x00suffix"))
    expect_nul_error("listdir: embedded null character in path", _os.listdir,
                     "\x00")
    expect_nul_error("readlink: embedded null character in path", _os._readlink,
                     source + "\x00suffix")
    expect_nul_error("rmdir: embedded null character in path", os.rmdir,
                     empty + "\x00suffix")
    for operation in (os.unlink, os.remove):
        expect_nul_error("unlink: embedded null character in path", operation,
                         source + "\x00suffix")

    for case in (
        (os.access, source, os.F_OK, "access"),
        (os.chmod, source, 0, "chmod"),
        (_os._lchmod, source, 0, "lchmod"),
        (os.mkdir, missing, 448, "mkdir"),
    ):
        operation = case[0]
        bad_path = case[1] + "\x00suffix"
        message = case[3] + ": embedded null character in path"
        expect_nul_error(message, operation, bad_path, case[2])
        expect_nul_error(message, operation, bad_path, None)

    for operation in (os.rename, os.replace):
        expect_nul_error("rename: embedded null character in src", operation,
                         source + "\x00", destination)
        expect_nul_error("rename: embedded null character in src", operation,
                         source + "\x00", None)
        expect_nul_error("rename: embedded null character in dst", operation,
                         source, destination + "\x00")
        expect_nul_error("rename: embedded null character in dst", operation,
                         missing, destination + "\x00")
        try:
            operation(None, destination + "\x00")
            assert False
        except TypeError:
            pass

    assert os.getcwd() == cwd
    assert len(os.listdir(directory)) == 2
    assert os.path.isdir(empty)
    assert os.stat(source)[0] == mode_before
finally:
    os.chdir(cwd)
    for name in os.listdir(directory):
        child = os.path.join(directory, name)
        if os.path.isdir(child):
            os.rmdir(child)
        else:
            os.unlink(child)
    os.rmdir(directory)
