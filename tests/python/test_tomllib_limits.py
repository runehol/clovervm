import tomllib


def repeated(text, count):
    parts = []
    for i in range(count):
        parts.append(text)
    return "".join(parts)


def rejects_at_limit(text):
    try:
        tomllib.loads(text)
    except RecursionError:
        return
    assert False, "expected the parser's RecursionError"


for opener in ["[", "{k="]:
    closer = "]" if opener == "[" else "}"
    parsed = tomllib.loads("key=" + repeated(opener, 128) + "1" + repeated(closer, 128))
    value = parsed["key"]
    for i in range(128):
        value = value[0 if opener == "[" else "k"]
    assert value == 1
    rejects_at_limit("key=" + repeated(opener, 129) + "1" + repeated(closer, 129))

key = repeated("x.", 999) + "y"
result = tomllib.loads("[" + key + "]\nz=1")
for i in range(999):
    result = result["x"]
assert result == {"y": {"z": 1}}
rejects_at_limit("[" + key + ".z]")

# All three power-of-two bases preserve a value spanning many bigint limbs.
values = tomllib.loads(
    "x=[0b" + repeated("1_", 1199) + "1, 0o" +
    repeated("7_", 399) + "7, 0x" + repeated("F_", 299) + "F]"
)["x"]
for value in values:
    assert value == (1 << 1200) - 1
