"""Compare files and directories using POSIX string paths."""

# The dircmp phases, defaults, and reports follow CPython's Lib/filecmp.py
# (3.15.2). Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

import io
import os
import stat


__all__ = ["clear_cache", "cmp", "dircmp", "cmpfiles", "DEFAULT_IGNORES"]

DEFAULT_IGNORES = ["RCS", "CVS", "tags", ".git", ".hg", ".bzr", "_darcs", "__pycache__"]

_BUFSIZE = 8192
_cache = {}


def clear_cache():
    """Clear cached content comparison results."""
    _cache.clear()


def _check_path(path):
    if not isinstance(path, str):
        raise TypeError("filecmp requires string paths")
    # The native stat and listdir wrappers pass paths to C string APIs.
    if str.find(path, "\x00") != -1:
        raise ValueError("embedded null character in path")


def _signature(path):
    _check_path(path)
    info = os.stat(path)
    return (stat.S_IFMT(info[stat.ST_MODE]), info[stat.ST_SIZE], info[stat.ST_MTIME])


def _compare_contents(f1, f2):
    with io.open(f1, "rb") as reader1, io.open(f2, "rb") as reader2:
        while True:
            chunk1 = reader1.read(_BUFSIZE)
            chunk2 = reader2.read(_BUFSIZE)
            if chunk1 != chunk2:
                return False
            if not chunk1:
                return True


def cmp(f1, f2, shallow=True):
    """Compare two regular files, accepting a matching stat signature by default."""
    sig1 = _signature(f1)
    sig2 = _signature(f2)
    if sig1[0] != stat.S_IFREG or sig2[0] != stat.S_IFREG:
        return False
    if shallow and sig1 == sig2:
        return True
    if sig1[1] != sig2[1]:
        return False

    key = (f1, f2, sig1, sig2)
    outcome = _cache.get(key)
    if outcome is None:
        outcome = _compare_contents(f1, f2)
        if len(_cache) > 100:
            clear_cache()
        _cache[key] = outcome
    return outcome


def cmpfiles(a, b, common, shallow=True):
    """Return lists of matching, mismatching, and uncomparable names."""
    matches = []
    mismatches = []
    errors = []
    for name in common:
        f1 = os.path.join(a, name)
        f2 = os.path.join(b, name)
        try:
            group = matches if cmp(f1, f2, shallow) else mismatches
        except OSError:
            group = errors
        except ValueError:
            group = errors
        group.append(name)
    return matches, mismatches, errors


def _listdir(path):
    _check_path(path)
    return os.listdir(path)


def _filter_names(names, excluded):
    result = []
    for name in names:
        if name not in excluded:
            result.append(name)
    return result


def _stat_type(path):
    try:
        _check_path(path)
        return stat.S_IFMT(os.stat(path)[stat.ST_MODE])
    except OSError:
        return None
    except ValueError:
        return None


class _PhaseAttribute:
    """Run the phase once its result is requested as an instance attribute."""

    def __init__(self, name, phase):
        self.name = name
        self.phase = phase

    def __get__(self, instance, owner):
        if instance is None:
            raise AttributeError(self.name)
        # The phase writes ordinary instance attributes, shadowing this descriptor.
        self.phase(instance)
        return getattr(instance, self.name)


class dircmp:
    """Compare two directories, computing each group of results on demand."""

    def __init__(self, a, b, ignore=None, hide=None, *, shallow=True):
        self.left = a
        self.right = b
        self.hide = [os.curdir, os.pardir] if hide is None else hide
        self.ignore = DEFAULT_IGNORES if ignore is None else ignore
        self.shallow = shallow

    def phase0(self):
        self.left_list = _filter_names(_listdir(self.left), self.hide + self.ignore)
        self.right_list = _filter_names(_listdir(self.right), self.hide + self.ignore)
        self.left_list.sort()
        self.right_list.sort()

    left_list = _PhaseAttribute("left_list", phase0)
    right_list = _PhaseAttribute("right_list", phase0)

    def phase1(self):
        # POSIX normcase is the identity. Dict keys preserve listing order.
        left_names = {}
        for name in self.left_list:
            left_names[name] = name
        right_names = {}
        for name in self.right_list:
            right_names[name] = name
        self.common = []
        self.left_only = []
        self.right_only = []
        for name in left_names:
            if name in right_names:
                self.common.append(left_names[name])
            else:
                self.left_only.append(left_names[name])
        for name in right_names:
            if name not in left_names:
                self.right_only.append(right_names[name])

    common = _PhaseAttribute("common", phase1)
    left_only = _PhaseAttribute("left_only", phase1)
    right_only = _PhaseAttribute("right_only", phase1)

    def phase2(self):
        self.common_dirs = []
        self.common_files = []
        self.common_funny = []
        for name in self.common:
            left_path = os.path.join(self.left, name)
            right_path = os.path.join(self.right, name)
            left_type = _stat_type(left_path)
            right_type = _stat_type(right_path)
            if left_type == right_type and left_type == stat.S_IFDIR:
                self.common_dirs.append(name)
            elif left_type == right_type and left_type == stat.S_IFREG:
                self.common_files.append(name)
            else:
                self.common_funny.append(name)

    common_dirs = _PhaseAttribute("common_dirs", phase2)
    common_files = _PhaseAttribute("common_files", phase2)
    common_funny = _PhaseAttribute("common_funny", phase2)

    def phase3(self):
        results = cmpfiles(
            self.left, self.right, self.common_files, self.shallow
        )
        self.same_files = results[0]
        self.diff_files = results[1]
        self.funny_files = results[2]

    same_files = _PhaseAttribute("same_files", phase3)
    diff_files = _PhaseAttribute("diff_files", phase3)
    funny_files = _PhaseAttribute("funny_files", phase3)

    def phase4(self):
        self.subdirs = {}
        for name in self.common_dirs:
            left_path = os.path.join(self.left, name)
            right_path = os.path.join(self.right, name)
            self.subdirs[name] = self.__class__(
                left_path, right_path, self.ignore, self.hide, shallow=self.shallow
            )

    subdirs = _PhaseAttribute("subdirs", phase4)

    def report(self):
        """Print a comparison of these directories."""
        print("diff", self.left, self.right)
        if self.left_only:
            self.left_only.sort()
            print("Only in", self.left, ":", self.left_only)
        if self.right_only:
            self.right_only.sort()
            print("Only in", self.right, ":", self.right_only)
        if self.same_files:
            self.same_files.sort()
            print("Identical files :", self.same_files)
        if self.diff_files:
            self.diff_files.sort()
            print("Differing files :", self.diff_files)
        if self.funny_files:
            self.funny_files.sort()
            print("Trouble with common files :", self.funny_files)
        if self.common_dirs:
            self.common_dirs.sort()
            print("Common subdirectories :", self.common_dirs)
        if self.common_funny:
            self.common_funny.sort()
            print("Common funny cases :", self.common_funny)

    def report_partial_closure(self):
        """Report on these directories and their common immediate children."""
        self.report()
        for child in self.subdirs.values():
            print()
            child.report()

    def report_full_closure(self):
        """Report on these directories and all common descendants."""
        self.report()
        for child in self.subdirs.values():
            print()
            child.report_full_closure()
