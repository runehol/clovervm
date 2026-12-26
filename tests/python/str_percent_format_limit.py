def expect_overflow(fmt, arg):
    try:
        fmt % arg
    except OverflowError as error:
        assert str(error) == "formatted string exceeds the 1,048,576-character limit"
        return
    raise AssertionError("expected percent formatting to exceed its output limit")


limit = 1048576
full = "%1048576s" % "\U0001f331"
assert len(full) == limit
assert full[-1] == "\U0001f331"
assert len(full % ()) == limit
expect_overflow(full + "x", ())
expect_overflow("%1048577s", "x")
expect_overflow("x%1048576s", "x")
expect_overflow("%1048576sx", "x")
expect_overflow("%1048576s%s", ("x", "x"))
expect_overflow("%(field)1048577s", {"field": "x"})
assert "%.2147483647s" % "x" == "x"
assert len("%.1048576d" % 0) == limit
expect_overflow("%+.1048576d", 0)

assert len("%.1048574f" % 1.25) == limit
assert len("%+.1048573f" % 1.25) == limit
expect_overflow("%.1048575f", 1.25)
expect_overflow("%+.1048574f", 1.25)
expect_overflow("%.1048574f", 10.0)
expect_overflow("x%.1048574f", 1.25)
assert "%.2147483647f" % float("inf") == "inf"

smallest = 5e-324
exact = "%.1074f" % smallest
padded = "%.1100f" % smallest
assert exact[-1] == "5"
assert padded[:len(exact)] == exact
assert padded[len(exact):] == "00000000000000000000000000"
