"""Compare CloverVM's supported struct formats with CPython 3.14.10."""

import argparse
from difflib import unified_diff
from pathlib import Path
import random
import struct
import subprocess
import sys
import tempfile


PRELUDE = """import struct
import sys

def show(call, *args):
    try:
        result = call(*args)
    except struct.error as exc:
        print("error", str(exc))
    else:
        print("ok", result.hex() if isinstance(result, bytes) else repr(result))

def check_pack_into(call, prefix, values, wire):
    for offset in (1, -len(wire) - 1):
        target = bytearray(b"<" + bytes(len(wire)) + b">")
        show(call, *(prefix + (target, offset) + values))
        print(target.hex())

def check(format, values, wire):
    spec = struct.Struct(format)
    print(repr(spec.format), spec.size, struct.calcsize(format))
    show(spec.pack, *values)
    show(struct.pack, format, *values)
    show(spec.unpack, wire)
    show(struct.unpack, format, bytearray(wire))
    show(spec.unpack, wire + b"x")
    show(struct.unpack, format, wire + b"x")
    framed = b"<" + wire + b">"
    check_pack_into(spec.pack_into, (), values, wire)
    check_pack_into(struct.pack_into, (format,), values, wire)
    show(spec.unpack_from, framed, 1)
    show(struct.unpack_from, format, bytearray(framed), -len(wire) - 1)
    if wire:
        print(list(spec.iter_unpack(wire + wire)))
        print(list(struct.iter_unpack(format, wire + wire)))

def check_overflow(format, value):
    show(struct.Struct(format).pack, value)
    show(struct.pack, format, value)
    target = bytearray(b"************")
    show(struct.pack_into, format, target, 1, value)
    end = 1 + struct.calcsize(format)
    foreign_prefixes = ">!" if sys.byteorder == "little" else "<"
    if format[0] in foreign_prefixes and format[-1] in "qQ":
        # CPython's opposite-endian encoder can write bytes before overflow.
        if sys.implementation.name == "clovervm":
            assert target[1:end] == bytes(end - 1)
        print(target[:1].hex(), target[end:].hex())
    else:
        print(target.hex())
"""
HALF_PATTERNS = """import struct

half = struct.Struct(">e")
double = struct.Struct(">d")
for raw in range(65536):
    wire = int.to_bytes(raw, 2, "big")
    value = half.unpack(wire)[0]
    print(double.pack(value).hex(), half.pack(value).hex())
"""

FLOAT_PATTERNS = """import struct

def check_float_wire(format, wire):
    value = struct.unpack(format, wire)[0]
    results = []
    for target in (">e", ">f", ">d", format):
        try:
            results.append(struct.pack(target, value).hex())
        except OverflowError as exc:
            results.append(str(exc))
    print(" | ".join(results))
"""

WIDTHS = {"b": 1, "h": 2, "i": 4, "l": 4, "q": 8}
OPTIONS = tuple(WIDTHS) + tuple(code.upper() for code in WIDTHS)


def limits(code):
    bits = WIDTHS[code.lower()] * 8
    if code.islower():
        return -(1 << (bits - 1)), (1 << (bits - 1)) - 1
    return 0, (1 << bits) - 1


def valid_case(format, values):
    wire = struct.pack(format, *values)
    return f"check({format!r}, {values!r}, {wire!r})"


def cases():
    randomizer = random.Random(0x53545255)
    for order in "<>!=":
        yield valid_case(order + "B2e0f3xf2d", (5, -0.0, 1.5, 1.25, -2.0, 3.5))
        yield valid_case(order + "0e0f0d", ())
        yield valid_case(order + "0?0c0s0p", (b"ignored", bytearray(b"ignored")))
        yield valid_case(order + "x0p2?4s2c260p0sH", (
            b"ignored", None, [0], bytearray(b"a\x00"), b"B", b"C",
            bytes(range(256)) + b"ABCDE", b"ignored", 1025,
        ))
        yield f"check({(order + '2?4p')!r}, (True, False, b'ABC'), {b'\xff\x00\xffABC'!r})"
        for code in OPTIONS:
            low, high = limits(code)
            yield valid_case(order + "4" + code, (low, high, 0, True))
            for value in (low - 1, high + 1, -(1 << 130), 1 << 130):
                yield f"check_overflow({order + code!r}, {value!r})"
        for _ in range(25):
            fields = [order]
            values = []
            for _ in range(randomizer.randrange(1, 12)):
                code = randomizer.choice(OPTIONS + ("x", "?", "c", "s", "p"))
                count = randomizer.randrange(5)
                fields.append(f"{count}{code}")
                if code in "sp":
                    payload = randomizer.randbytes(randomizer.randrange(9))
                    values.append(bytearray(payload) if randomizer.randrange(2) else payload)
                elif code == "c":
                    values.extend(randomizer.randbytes(1) for _ in range(count))
                elif code == "?":
                    values.extend(randomizer.choice((False, True, None, 4, b"", b"x"))
                                  for _ in range(count))
                elif code != "x":
                    values.extend(randomizer.randint(*limits(code)) for _ in range(count))
            yield valid_case(" ".join(fields), tuple(values))


def float_patterns():
    randomizer = random.Random(0x49454545)
    for code, width, sample in (
        ("f", 4, (0, 1, 0x007fffff, 0x00800000, 0x7f7fffff, 0x7f800000,
                  0x7f800001, 0x7fbfffff, 0x7fc00000, 0x7fffffff)),
        ("d", 8, (0, 1, 0x000fffffffffffff, 0x0010000000000000,
                  0x3ff0020000000001, 0x40effdffffffffff, 0x40effe0000000000,
                  0x47efffffefffffff, 0x47effffff0000000, 0x7fefffffffffffff,
                  0x7ff0000000000000, 0x7ff0000000000001, 0x7ff0040000000000,
                  0x7ff0000020000000, 0x7ff8123456789abc, 0x7fffffffffffffff)),
    ):
        sign = 1 << (8 * width - 1)
        values = sample + tuple(bits | sign for bits in sample)
        values += tuple(randomizer.getrandbits(8 * width) for _ in range(128))
        for bits in values:
            for prefix, byteorder in ((">", "big"), ("<", "little")):
                wire = bits.to_bytes(width, byteorder)
                yield f"check_float_wire({prefix + code!r}, {wire!r})"


def check_case_batches(root, vm, script, prelude, entries):
    # Keep generated modules below the VM's per-code-object constant limit.
    for offset in range(0, len(entries), 12):
        batch = entries[offset:offset + 12]
        script.write_text(prelude + "\n".join(batch) + "\n", encoding="ascii")
        results = [
            subprocess.check_output([executable, script], cwd=root, text=True)
            for executable in (sys.executable, vm)
        ]
        if results[0] != results[1]:
            diff = unified_diff(
                results[0].splitlines(), results[1].splitlines(),
                fromfile="CPython", tofile="CloverVM",
            )
            raise AssertionError("\n".join(batch + list(diff)))


def check_half_patterns(root, vm, script):
    script.write_text(HALF_PATTERNS, encoding="ascii")
    expected, actual = (
        subprocess.check_output([executable, script], cwd=root, text=True).splitlines()
        for executable in (sys.executable, vm)
    )
    assert len(expected) == len(actual) == 65536
    for bits, (reference, result) in enumerate(zip(expected, actual)):
        if reference != result:
            raise AssertionError(f"binary16 word 0x{bits:04x}: {reference} != {result}")



def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--vm", type=Path, required=True)
    args = parser.parse_args()
    assert sys.version_info[:3] == (3, 14, 10), sys.version
    root = Path(__file__).resolve().parents[2]
    vm = args.vm.resolve()
    fixture = root / "tests/python/test_struct.py"
    for executable in (sys.executable, vm):
        subprocess.run([executable, fixture], cwd=root, check=True)

    entries = list(cases())
    float_entries = list(float_patterns())
    with tempfile.TemporaryDirectory(prefix="clover-struct-differential-") as folder:
        script = Path(folder) / "cases.py"
        check_case_batches(root, vm, script, PRELUDE, entries)
        check_case_batches(root, vm, script, FLOAT_PATTERNS, float_entries)
        check_half_patterns(root, vm, script)
    print(f"{len(entries)} API cases, {len(float_entries)} binary32/binary64 cases, "
          "and all 65,536 binary16 words passed")



if __name__ == "__main__":
    main()
