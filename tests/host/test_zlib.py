"""Bidirectional interoperability with CPython 3.15.2 and system zlib."""
import ast
from pathlib import Path
import random
import subprocess
import sys
import tempfile
import zlib


def main():
    root = Path(__file__).resolve().parents[2]
    binary = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "build-debug/src/clovervm"
    cases = []
    lines = [
        "import zlib",
        "def check(data, stream, level, window, decoder):",
        "    assert zlib.decompress(stream, decoder, 1) == data",
        "    print(repr(zlib.compress(data, level, window)))",
    ]
    rng = random.Random(42)
    for payload in (b"", bytes(range(256)), rng.randbytes(1024), b"ab" * 4096):
        lines.append(f"data = {payload!r}")
        lines.append("for case in [")
        for level in range(-1, 10):
            for window in (8, 9, 15, -9, -15):
                decoder = 15 if window > 0 else -15
                stream = zlib.compress(payload, level, window)
                lines.append(f"    ({stream!r}, {level}, {window}, {decoder}),")
                cases.append((payload, decoder))
        lines.extend(["]:", "    check(data, *case)"])
    with tempfile.TemporaryDirectory() as folder:
        source = Path(folder) / "interop.py"
        source.write_text("\n".join(lines) + "\n")
        output = subprocess.check_output([binary, source], text=True)
    for line, (payload, decoder) in zip(output.splitlines(), cases, strict=True):
        assert zlib.decompress(ast.literal_eval(line), decoder) == payload
    print(f"{len(cases)} bidirectional zlib cases passed")


if __name__ == "__main__":
    main()
