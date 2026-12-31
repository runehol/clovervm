"""Lexical POSIX paths and filesystem operations."""

__all__ = ["PurePosixPath", "Path"]


def _suffix_start(name):
    dot = name.rfind(".")
    if dot > 0 and name[:dot].lstrip("."):
        return dot
    return len(name)


def _replacement_text(value, argument):
    if not isinstance(value, str):
        raise TypeError(argument + " must be a str")
    return str.__str__(value)


def _common_prefix_length(tail, base_tail):
    limit = min(len(tail), len(base_tail))
    for index in range(limit):
        if tail[index] != base_tail[index]:
            return index
    return limit


class _PathParents:
    def __init__(self, path):
        self._path_type = path.__class__
        self._root = path._root
        self._tail = path._tail

    def __len__(self):
        return len(self._tail)

    def __getitem__(self, idx):
        length = len(self._tail)
        if isinstance(idx, slice):
            ancestors = []
            for index in range(*idx.indices(length)):
                ancestors.append(self[index])
            return tuple(ancestors)
        if idx >= length or idx < -length:
            raise IndexError(idx)
        if idx < 0:
            idx += length
        return self._path_type(self._root + "/".join(self._tail[:-idx - 1]))

    def __iter__(self):
        return _PathParentsIterator(self)

    def __repr__(self):
        return "<" + self._path_type.__name__ + ".parents>"


class _PathParentsIterator:
    def __init__(self, parents):
        self._parents = parents
        self._index = 0

    def __iter__(self):
        return self

    def __next__(self):
        index = self._index
        if index < 0:
            raise ValueError("generator already executing")
        parents = self._parents
        if parents is None:
            raise StopIteration
        # Subclass construction can reenter the iterator. An uncaught exception
        # closes it, like the sequence iterator in CPython.
        self._index = -1
        self._parents = None
        try:
            ancestor = parents[index]
        except IndexError:
            raise StopIteration
        except StopIteration:
            raise RuntimeError("generator raised StopIteration")
        finally:
            self._index = index + 1
        self._parents = parents
        return ancestor


class PurePosixPath:
    """A POSIX path supporting lexical operations without filesystem I/O."""

    def __init__(self, *segments):
        root = ""
        retained = []
        for segment in segments:
            if isinstance(segment, PurePosixPath):
                segment = segment._path
            elif not isinstance(segment, str):
                raise TypeError("path segment must be a str or PurePosixPath")

            if str.startswith(segment, "/"):
                root = "/"
                retained = [segment]
            else:
                retained.append(segment)

        if root:
            first = retained[0]
            if str.startswith(first, "//") and not str.startswith(first, "///"):
                root = "//"

        # Normalize only after the final absolute segment is known.
        parts = []
        for segment in retained:
            for part in str.split(segment, "/"):
                if part != "" and part != ".":
                    parts.append(part)

        self._path = (root + "/".join(parts)) or "."
        self._root = root
        self._tail = tuple(parts)

    def __str__(self):
        return self._path

    def __fspath__(self):
        return str(self)

    def as_posix(self):
        text = str(self)
        if text.__class__ is str:
            return text
        return text.replace("/", "/")

    def is_absolute(self):
        return bool(self._root)

    def joinpath(self, *pathsegments):
        return self.__class__(self, *pathsegments)

    def __truediv__(self, key):
        try:
            return self.__class__(self, key)
        except TypeError:
            return NotImplemented

    def __rtruediv__(self, key):
        try:
            return self.__class__(key, self)
        except TypeError:
            return NotImplemented

    @property
    def parts(self):
        if self.drive or self.root:
            return (self.drive + self.root,) + self._tail
        return self._tail

    @property
    def anchor(self):
        return self.drive + self.root

    @property
    def root(self):
        return self._root

    @property
    def drive(self):
        return ""

    @property
    def name(self):
        path = self._path
        if path == ".":
            return ""
        return path[path.rfind("/") + 1:]

    @property
    def parent(self):
        path = self._path
        if path == "." or path == "/" or path == "//":
            return self
        end = path.rfind("/")
        if end < 0:
            return self.__class__("")
        if end == 0 or (end == 1 and path.startswith("//")):
            end += 1
        return self.__class__(path[:end])

    @property
    def parents(self):
        return _PathParents(self)

    @property
    def suffix(self):
        name = self.name
        return name[_suffix_start(name):]

    @property
    def suffixes(self):
        suffixes = []
        for extension in self.name.lstrip(".").split(".")[1:]:
            suffixes.append("." + extension)
        return suffixes

    @property
    def stem(self):
        name = self.name
        return name[:_suffix_start(name)]

    def with_name(self, name):
        name = _replacement_text(name, "name")
        if not name or name == "." or "/" in name:
            raise ValueError("Invalid name " + repr(name))
        if not self._tail:
            raise ValueError(repr(self._path) + " has an empty name")
        parts = self._tail[:-1] + (name,)
        return self.__class__(self._root + "/".join(parts))

    def with_stem(self, stem):
        suffix = self.suffix
        stem = _replacement_text(stem, "stem")
        if not suffix:
            return self.with_name(stem)
        if not stem:
            raise ValueError(repr(self._path) + " has a non-empty suffix")
        return self.with_name(stem + suffix)

    def with_suffix(self, suffix):
        stem = self.stem
        if not stem:
            raise ValueError(repr(self._path) + " has an empty name")
        suffix = _replacement_text(suffix, "suffix")
        if suffix and not suffix.startswith("."):
            raise ValueError("Invalid suffix " + repr(suffix))
        return self.with_name(stem + suffix)

    def is_relative_to(self, other):
        if not isinstance(other, PurePosixPath):
            other = PurePosixPath(other)
        if self._root != other._root:
            return False
        tail = self._tail
        base_tail = other._tail
        base_length = len(base_tail)
        return base_length <= len(tail) and _common_prefix_length(tail, base_tail) == base_length

    def relative_to(self, other, *, walk_up=False):
        if not isinstance(other, PurePosixPath):
            other = PurePosixPath(other)
        # Retain the original components and spelling across walk_up truth calls.
        tail = self._tail
        base_tail = other._tail
        path_text = self._path
        base_text = other._path
        common = -1
        if self._root == other._root:
            common = _common_prefix_length(tail, base_tail)
        parts = []
        # A mismatched root also leaves the anchor itself unmatched.
        for level in range(len(base_tail), common, -1):
            if not walk_up:
                raise ValueError(
                    repr(path_text) + " is not in the subpath of " + repr(base_text)
                )
            if not level:
                raise ValueError(
                    repr(path_text) + " and " + repr(base_text) + " have different anchors"
                )
            if base_tail[level - 1] == "..":
                raise ValueError("'..' segment in " + repr(base_text) + " cannot be walked")
            if common >= 0:
                parts.append("..")
        parts.extend(tail[common:])
        return self.__class__("/".join(parts))


class _PathDirectoryIterator:
    def __init__(self, path_type, prefix, names):
        self._path_type = path_type
        self._prefix = prefix
        self._names = iter(names)
        self._running = False

    def __iter__(self):
        return self

    def __next__(self):
        if self._running:
            raise ValueError("generator already executing")
        names = self._names
        if names is None:
            raise StopIteration

        # If advancing or constructing the child raises, leave the iterator closed.
        self._names = None
        name = next(names)
        self._running = True
        try:
            child = self._path_type(self._prefix + name)
        except StopIteration:
            raise RuntimeError("generator raised StopIteration")
        finally:
            self._running = False
        self._names = names
        return child


def _path_stat_or_none(path, follow_symlinks):
    import os

    stat_path = os.stat if follow_symlinks else os.lstat
    try:
        return stat_path(str(path))
    except OSError:
        return None
    except ValueError:
        return None


def _move_path(operation, path, target):
    source = str(path)
    if isinstance(target, PurePosixPath):
        operation(source, str(target))
        return target
    # Preserve the spelling for the syscall and construct the result after it succeeds.
    operation(source, target)
    return path.__class__(target)


class Path(PurePosixPath):
    """A POSIX path with filesystem resolution and file I/O."""

    def resolve(self, strict=False):
        import os

        return self.__class__(os.path._realpath(str(self), strict))

    def iterdir(self):
        """Iterate over paths to the immediate children in arbitrary order."""
        import os

        path = str.__str__(str(self))
        names = os.listdir(path)
        if path == ".":
            prefix = ""
        elif path.endswith("/"):
            prefix = path
        else:
            prefix = path + "/"
        return _PathDirectoryIterator(self.__class__, prefix, names)

    def exists(self, *, follow_symlinks=True):
        """Return whether this path exists."""
        return _path_stat_or_none(self, follow_symlinks) is not None

    def is_dir(self, *, follow_symlinks=True):
        """Return whether this path refers to a directory."""
        import stat

        st = _path_stat_or_none(self, follow_symlinks)
        return st is not None and stat.S_ISDIR(st[stat.ST_MODE])

    def is_file(self, *, follow_symlinks=True):
        import os
        import stat

        path = str(self)
        if follow_symlinks:
            return os.path.isfile(path)
        st = os.path._stat_or_none(os.lstat, path)
        return st is not None and stat.S_ISREG(st[stat.ST_MODE])

    def is_symlink(self):
        """Return whether this path is a symbolic link."""
        import stat

        st = _path_stat_or_none(self, False)
        return st is not None and stat.S_ISLNK(st[stat.ST_MODE])

    def samefile(self, other_path):
        """Return whether both paths refer to the same file or directory."""
        import os

        source_stat = os.stat(str(self))
        if not isinstance(other_path, PurePosixPath):
            other_path = PurePosixPath(other_path)
        return os.path.samestat(source_stat, os.stat(str(other_path)))

    def mkdir(self, mode=0o777, parents=False, exist_ok=False):
        """Create this directory, optionally creating missing parents."""
        import os

        try:
            os.mkdir(str(self), mode)
        except FileNotFoundError:
            if not parents:
                raise
            parent = self.parent
            if parent is self:
                raise
            parent.mkdir(parents=True, exist_ok=True)
            self.mkdir(mode, parents=False, exist_ok=exist_ok)
        except OSError:
            # The OS can report errors other than EEXIST for an existing directory.
            if not exist_ok or not self.is_dir():
                raise

    def unlink(self, missing_ok=False):
        """Remove this file or symlink."""
        import os

        try:
            os.unlink(str(self))
        except FileNotFoundError:
            if not missing_ok:
                raise

    def rmdir(self):
        """Remove this directory if it is empty."""
        import os

        os.rmdir(str(self))

    def rename(self, target):
        """Rename this path and return the target path."""
        import os

        return _move_path(os.rename, self, target)

    def replace(self, target):
        """Move this path over the target if it exists and return the target path."""
        import os

        return _move_path(os.replace, self, target)

    def open(self, mode="r", buffering=-1, encoding=None, errors=None, newline=None):
        """Open this path through the shared stream factory."""
        import io

        return io.open(self, mode, buffering, encoding, errors, newline)

    def read_bytes(self):
        """Read the file in binary mode and close it."""
        with self.open(mode="rb", buffering=0) as stream:
            return stream.readall()

    def write_bytes(self, data):
        """Write binary data, close the file, and return the byte count."""
        # Validate and snapshot mutable input before rendering or opening the path.
        if isinstance(data, bytearray):
            data = bytes(data)
        elif not isinstance(data, bytes):
            raise TypeError("write_bytes() requires bytes or bytearray")

        with self.open(mode="wb") as stream:
            return stream.write(data)

    def read_text(self, encoding=None, errors=None, newline=None):
        with self.open(mode="r", encoding=encoding, errors=errors, newline=newline) as stream:
            return stream.read()

    def write_text(self, data, encoding=None, errors=None, newline=None):
        """Write text, close the file, and return the character count."""
        if not isinstance(data, str):
            raise TypeError("write_text() requires str")
        with self.open(mode="w", encoding=encoding, errors=errors, newline=newline) as stream:
            return stream.write(data)
