import os
import stat


curdir = "."
pardir = ".."
sep = "/"
pathsep = ":"
defpath = "/bin:/usr/bin"
extsep = "."
altsep = None
devnull = "/dev/null"


def _all_sep(path):
    return len(path) > 0 and path.count(sep) == len(path)


def isabs(path):
    return path.startswith(sep)


def normcase(path):
    return path


def _path_parts(path):
    # Keep '..' lexical; relpath normalizes through abspath before calling.
    parts = []
    for part in path.split(sep):
        if part != "" and part != curdir:
            parts.append(part)
    return parts


def _prefix(parts, n):
    result = []
    idx = 0
    while idx < n:
        result.append(parts[idx])
        idx = idx + 1
    return result


def _stat_or_none(stat_fn, path):
    try:
        return stat_fn(path)
    except OSError:
        return None
    except ValueError:
        return None


def _is_var_char(ch):
    return (
        ("a" <= ch and ch <= "z")
        or ("A" <= ch and ch <= "Z")
        or ("0" <= ch and ch <= "9")
        or ch == "_"
    )


def join(path, *paths):
    if not isinstance(path, str):
        raise TypeError("join requires string paths")
    result = path
    for item in paths:
        if not isinstance(item, str):
            raise TypeError("join requires string paths")
        if item.startswith(sep) or not result:
            result = item
        elif result.endswith(sep):
            result += item
        else:
            result += sep + item
    return result


def split(path):
    sep_idx = path.rfind(sep)
    if sep_idx < 0:
        return ("", path)

    head = path[:sep_idx + 1]
    tail = path[sep_idx + 1:]
    if not _all_sep(head):
        head = head.rstrip(sep)
    return (head, tail)


def splitdrive(path):
    return ("", path)


def splitroot(path, /):
    if not isinstance(path, str):
        raise TypeError("splitroot requires a string path")
    if not isabs(path):
        return ("", "", path)
    if path.startswith("//") and not path.startswith("///"):
        return ("", "//", path[2:])
    return ("", sep, path[1:])


def splitext(path):
    sep_idx = path.rfind(sep)
    dot_idx = path.rfind(extsep)
    filename_start = sep_idx + 1

    if dot_idx <= filename_start:
        return (path, "")

    idx = filename_start
    while idx < dot_idx and path[idx] == extsep:
        idx = idx + 1
    if idx == dot_idx:
        return (path, "")

    return (path[:dot_idx], path[dot_idx:])


def dirname(path):
    return split(path)[0]


def basename(path):
    return path[path.rfind(sep) + 1:]


def commonprefix(paths):
    if len(paths) == 0:
        return ""
    prefix = paths[0]
    path_idx = 1
    while path_idx < len(paths):
        path = paths[path_idx]
        char_idx = 0
        limit = len(prefix)
        if len(path) < limit:
            limit = len(path)
        while char_idx < limit and prefix[char_idx] == path[char_idx]:
            char_idx = char_idx + 1
        prefix = prefix[:char_idx]
        path_idx = path_idx + 1
    return prefix


def commonpath(paths):
    if len(paths) == 0:
        raise ValueError

    first = paths[0]
    absolute = isabs(first)
    common = _path_parts(first)

    path_idx = 1
    while path_idx < len(paths):
        path = paths[path_idx]
        if isabs(path) != absolute:
            raise ValueError
        parts = _path_parts(path)
        part_idx = 0
        limit = len(common)
        if len(parts) < limit:
            limit = len(parts)
        while part_idx < limit and common[part_idx] == parts[part_idx]:
            part_idx = part_idx + 1
        common = _prefix(common, part_idx)
        path_idx = path_idx + 1

    joined = sep.join(common)
    if absolute:
        return sep + joined
    return joined


def exists(path):
    try:
        return os.access(path, os.F_OK)
    except ValueError:
        return False


def lexists(path):
    return _stat_or_none(os.lstat, path) is not None


def isdir(path):
    try:
        mode = os.stat(path)[0]
    except OSError:
        return False
    except ValueError:
        return False
    return stat.S_ISDIR(mode)


def isfile(path):
    try:
        mode = os.stat(path)[0]
    except OSError:
        return False
    except ValueError:
        return False
    return stat.S_ISREG(mode)


def islink(path):
    st = _stat_or_none(os.lstat, path)
    if st is None:
        return False
    return stat.S_ISLNK(st[stat.ST_MODE])


def samestat(stat1, stat2):
    return (
        stat1[stat.ST_INO] == stat2[stat.ST_INO]
        and stat1[stat.ST_DEV] == stat2[stat.ST_DEV]
    )


def getsize(filename, /):
    """Return the size in bytes reported by os.stat()."""
    return os.stat(filename)[stat.ST_SIZE]


def getatime(filename, /):
    """Return the last access time in seconds since the epoch."""
    return os.stat(filename)[stat.ST_ATIME]


def getmtime(filename, /):
    """Return the last modification time in seconds since the epoch."""
    return os.stat(filename)[stat.ST_MTIME]


def getctime(filename, /):
    """Return the last metadata change time in seconds since the epoch."""
    return os.stat(filename)[stat.ST_CTIME]


def samefile(path1, path2):
    return samestat(os.stat(path1), os.stat(path2))


def ismount(path):
    try:
        path_stat = os.lstat(path)
        parent_stat = os.lstat(join(path, pardir))
    except OSError:
        return False
    except ValueError:
        return False
    return (
        path_stat[stat.ST_DEV] != parent_stat[stat.ST_DEV]
        or path_stat[stat.ST_INO] == parent_stat[stat.ST_INO]
    )


def abspath(path):
    if isabs(path):
        return normpath(path)
    return normpath(join(os.getcwd(), path))


# Adapted from CPython's Lib/posixpath.py at v3.14.10.
# Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.
def _realpath(path, strict):
    import _os
    import errno

    strict = bool(strict)
    resolved = sep if isabs(path) else os.getcwd()
    pending = path.split(sep)[::-1]
    remaining = len(pending)
    links = {}
    while pending:
        part = pending.pop()
        if part is None:
            # The target is complete. Cache it under the original link name.
            links[pending.pop()] = resolved
            continue
        remaining -= 1
        if not part or part == curdir:
            continue
        if part == pardir:
            resolved = dirname(resolved)
            continue
        candidate = join(resolved, part)
        try:
            mode = os.lstat(candidate)[stat.ST_MODE]
            if not stat.S_ISLNK(mode):
                if strict and remaining and not stat.S_ISDIR(mode):
                    raise OSError(errno.ENOTDIR, os.strerror(errno.ENOTDIR), candidate)
                resolved = candidate
                continue
            if candidate in links:
                target = links[candidate]
                if target is not None:
                    resolved = target
                    continue
                if strict:
                    raise OSError(errno.ELOOP, os.strerror(errno.ELOOP), candidate)
                resolved = candidate
                continue
            target = _os._readlink(candidate)
        except OSError:
            if strict:
                raise
            resolved = candidate
            continue

        if isabs(target):
            resolved = sep
        links[candidate] = None
        pending.append(candidate)
        pending.append(None)
        target_parts = target.split(sep)
        pending.extend(target_parts[::-1])
        remaining += len(target_parts)
    return resolved


def expanduser(path):
    if not path.startswith("~"):
        return path

    slash_idx = path.find(sep)
    if slash_idx < 0:
        name = path[1:]
        rest = ""
    else:
        name = path[1:slash_idx]
        rest = path[slash_idx:]

    if name != "":
        return path

    home = os.getenv("HOME")
    if home is None:
        return path
    home = home.rstrip(sep)
    expanded = home + rest
    if expanded == "":
        return sep
    return expanded


def expandvars(path):
    result = ""
    idx = 0
    while idx < len(path):
        ch = path[idx]
        if ch != "$":
            result = result + ch
            idx = idx + 1
        elif idx + 1 < len(path) and path[idx + 1] == "{":
            end = path.find("}", idx + 2)
            if end < 0:
                result = result + path[idx:]
                idx = len(path)
            else:
                name = path[idx + 2:end]
                value = os.getenv(name)
                if name == "" or value is None:
                    result = result + path[idx : end + 1]
                else:
                    result = result + value
                idx = end + 1
        else:
            end = idx + 1
            while end < len(path) and _is_var_char(path[end]):
                end = end + 1
            if end == idx + 1:
                result = result + "$"
                idx = idx + 1
            else:
                name = path[idx + 1:end]
                value = os.getenv(name)
                if value is None:
                    result = result + path[idx:end]
                else:
                    result = result + value
                idx = end
    return result


def normpath(path):
    if path == "":
        return curdir

    initial_slashes = path.startswith(sep)
    if (
        initial_slashes
        and path.startswith(sep + sep)
        and not path.startswith(sep + sep + sep)
    ):
        initial_slashes = 2

    new_comps = []
    comps = path.split(sep)
    for comp in comps:
        if comp == "" or comp == curdir:
            pass
        elif (
            comp != pardir
            or (not initial_slashes and len(new_comps) == 0)
            or (len(new_comps) > 0 and new_comps[-1] == pardir)
        ):
            new_comps.append(comp)
        elif len(new_comps) > 0:
            new_comps.pop()

    result = sep.join(new_comps)
    if initial_slashes:
        result = sep + result
    if initial_slashes == 2:
        result = sep + result
    if result == "":
        return curdir
    return result


def relpath(path, start=curdir):
    if path == "":
        raise ValueError

    start_parts = _path_parts(abspath(start))
    path_parts = _path_parts(abspath(path))
    idx = 0
    limit = len(start_parts)
    if len(path_parts) < limit:
        limit = len(path_parts)
    while idx < limit and start_parts[idx] == path_parts[idx]:
        idx = idx + 1

    result_parts = []
    start_idx = idx
    while start_idx < len(start_parts):
        result_parts.append(pardir)
        start_idx = start_idx + 1

    path_idx = idx
    while path_idx < len(path_parts):
        result_parts.append(path_parts[path_idx])
        path_idx = path_idx + 1

    if len(result_parts) == 0:
        return curdir
    return sep.join(result_parts)
