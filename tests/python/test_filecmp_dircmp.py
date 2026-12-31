# Report, shallow comparison, and subclass cases adapted from CPython
# Lib/test/test_filecmp.py (3.15.2). Copyright (c) Python Software Foundation.
# The derived portions are licensed under the PSF License Agreement.

import filecmp
import io
import os
import sys
import tempfile


def write_file(path, data):
    with io.open(path, "wb") as stream:
        stream.write(data)


def remove_tree(path):
    for name in os.listdir(path):
        entry = os.path.join(path, name)
        if os.path.isdir(entry):
            remove_tree(entry)
        else:
            os.unlink(entry)
    os.rmdir(path)


def check_filters(left, right):
    expected_ignores = ["RCS", "CVS", "tags", ".git", ".hg", ".bzr", "_darcs", "__pycache__"]
    assert filecmp.DEFAULT_IGNORES == expected_ignores
    first = filecmp.dircmp(a=left, b=right)
    second = filecmp.dircmp(left, right, None, None, shallow=True)
    assert first.left == left and first.right == right
    assert first.hide == [".", ".."] and first.hide is not second.hide
    assert first.ignore is second.ignore and first.ignore is filecmp.DEFAULT_IGNORES
    assert not hasattr(filecmp.dircmp, "common")
    assert first.left_list == ["A", "hide-me", "ignore-me", "z"]
    assert first.right_list == ["a", "z"]
    assert first.common == ["z"]
    assert first.left_only == ["A", "hide-me", "ignore-me"]
    assert first.right_only == ["a"]

    ignore = ["ignore-me"]
    hide = ["hide-me"]
    custom = filecmp.dircmp(left, right, ignore, hide)
    assert custom.ignore is ignore and custom.hide is hide
    assert custom.left_list == [".git", "A", "z"]
    try:
        filecmp.dircmp(left, right, None, None, False)
        assert False
    except TypeError:
        pass


def check_lazy_and_cached(left, right):
    paths = []
    for name in ("data", "late", "mix", "stat-error", "sub"):
        paths.append((os.path.join(left, name), os.path.join(right, name)))
    data = paths[0]
    late = paths[1]
    mix = paths[2]
    stat_error = paths[3]
    sub = paths[4]
    for pair in (data, late, stat_error):
        write_file(pair[0], b"a")
        write_file(pair[1], b"b")
    os.mkdir(mix[0])
    write_file(mix[1], b"x")
    os.mkdir(sub[0])
    os.mkdir(sub[1])

    class Comparison(filecmp.dircmp):
        pass

    real_listdir = os.listdir
    real_stat = os.stat
    signature = real_stat(data[0])
    listings = []
    stats = []

    def listdir(path):
        listings.append(path)
        return real_listdir(path)

    def stat(path):
        stats.append(path)
        if path == data[0] or path == data[1]:
            return signature
        if path == stat_error[0]:
            raise ValueError("injected stat failure")
        return real_stat(path)

    os.listdir = listdir
    os.stat = stat
    filecmp.clear_cache()
    try:
        shallow = filecmp.dircmp(left, right)
        deep = Comparison(left, right, ["omit"], [], shallow=False)
        assert listings == [] and stats == []
        assert not hasattr(deep, "unknown_attribute")
        assert listings == [] and stats == []
        assert deep.common == ["data", "late", "mix", "stat-error", "sub"]
        assert listings == [left, right] and stats == []
        children = deep.subdirs
        assert list(children) == ["sub"]
        child = children["sub"]
        assert child.__class__ is Comparison and child.shallow is False
        assert child.left == sub[0] and child.right == sub[1]
        assert child.hide is deep.hide and child.ignore is deep.ignore
        assert deep.common_funny == ["mix", "stat-error"]
        assert deep.common_dirs == ["sub"] and deep.common_files == ["data", "late"]
        expected_stats = []
        for pair in paths:
            expected_stats.extend(pair)
        assert stats == expected_stats and listings == [left, right]
        assert deep.subdirs is children
        assert child.common == [] and listings == [left, right, sub[0], sub[1]]

        os.unlink(late[1])
        assert deep.diff_files == ["data"] and deep.funny_files == ["late"]
        assert deep.same_files == [] and stats == expected_stats + list(data) + list(late)
        assert shallow.same_files == ["data"]
        write_file(data[1], b"a")
        assert filecmp.dircmp(left, right, shallow=False).diff_files == ["data"]
        filecmp.clear_cache()
        assert deep.diff_files == ["data"]
        assert filecmp.dircmp(left, right, shallow=False).same_files == ["data"]
        replacement = ["assigned"]
        deep.diff_files = replacement
        assert deep.diff_files is replacement
        del deep.diff_files
        assert deep.diff_files == [] and deep.same_files == ["data"]
        assert deep.funny_files == ["late"]
    finally:
        os.listdir = real_listdir
        os.stat = real_stat
        filecmp.clear_cache()


def check_replaced_listings():
    first = "".join(["dupli", "cate"])
    second = "".join(["dupli", "cate"])
    assert first == second and first is not second
    comparison = filecmp.dircmp(".", ".")
    comparison.left_list = [first, second]
    comparison.right_list = ["duplicate"]
    assert len(comparison.common) == 1 and comparison.common[0] is second

    comparison = filecmp.dircmp(".", ".")
    comparison.left_list = []
    comparison.right_list = [first, second]
    assert len(comparison.right_only) == 1 and comparison.right_only[0] is second


def check_listing_errors(left, right):
    comparison = filecmp.dircmp(left, right + "\x00suffix")
    try:
        comparison.left_list
        assert False
    except ValueError:
        pass
    # The first side was read before the error on the second side.
    assert "data" in comparison.left_list
    comparison.right = right
    assert "data" in comparison.right_list

    missing = os.path.join(right, "missing")
    comparison = filecmp.dircmp(missing, right)
    try:
        comparison.common
        assert False
    except FileNotFoundError:
        pass
    os.mkdir(missing)
    assert comparison.common == []


def check_reports(left, right):
    left_sub = os.path.join(left, "sub")
    right_sub = os.path.join(right, "sub")
    left_leaf = os.path.join(left_sub, "leaf")
    right_leaf = os.path.join(right_sub, "leaf")
    for directory in (left_sub, right_sub, left_leaf, right_leaf):
        os.mkdir(directory)
    write_file(os.path.join(left, "a"), b"same")
    write_file(os.path.join(right, "a"), b"same")
    write_file(os.path.join(left, "only"), b"")
    write_file(os.path.join(left_leaf, "delta"), b"a")
    write_file(os.path.join(right_leaf, "delta"), b"bb")

    root_report = (
        "diff " + left + " " + right + "\n"
        + "Only in " + left + " : ['only']\n"
        + "Identical files : ['a']\n"
        + "Common subdirectories : ['sub']\n"
    )
    partial_report = (
        root_report + "\ndiff " + left_sub + " " + right_sub + "\n"
        + "Common subdirectories : ['leaf']\n"
    )
    full_report = (
        partial_report + "\ndiff " + left_leaf + " " + right_leaf + "\n"
        + "Differing files : ['delta']\n"
    )
    previous = sys.stdout
    try:
        comparison = filecmp.dircmp(left, right, shallow=False)
        sys.stdout = io.StringIO()
        assert comparison.report() is None
        assert sys.stdout.getvalue() == root_report
        sys.stdout = io.StringIO()
        assert comparison.report_partial_closure() is None
        assert sys.stdout.getvalue() == partial_report
        sys.stdout = io.StringIO()
        assert comparison.report_full_closure() is None
        assert sys.stdout.getvalue() == full_report
    finally:
        sys.stdout = previous


def check_dircmp():
    root = tempfile.mkdtemp()
    try:
        left = os.path.join(root, "left")
        right = os.path.join(root, "right")
        os.mkdir(left)
        os.mkdir(right)
        for name in ("z", "A", "hide-me", "ignore-me", ".git"):
            write_file(os.path.join(left, name), b"")
        for name in ("z", "a"):
            write_file(os.path.join(right, name), b"")
        check_filters(left, right)
        remove_tree(left)
        remove_tree(right)
        os.mkdir(left)
        os.mkdir(right)
        check_lazy_and_cached(left, right)
        check_listing_errors(left, right)
        remove_tree(left)
        remove_tree(right)
        os.mkdir(left)
        os.mkdir(right)
        check_reports(left, right)
    finally:
        filecmp.clear_cache()
        remove_tree(root)


check_dircmp()
check_replaced_listings()
