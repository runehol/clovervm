"""Compare CloverVM's managed HTML helpers with CPython 3.14.10.

Run with python3.14 tests/host/test_html.py [--vm build-debug/src/clovervm].
"""
import argparse
import html
import html.entities
import inspect
from pathlib import Path
import random
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
FIXTURE = ROOT / 'tests/python/test_html.py'


def cases():
    for name in sorted(html.entities.html5):
        for suffix in ('', 'z', '=;&', '\U0001f642&amp;'):
            yield 'unescape', ('&' + name + suffix,)
        if name.endswith(';') and name[:-1] not in html.entities.html5:
            yield 'unescape', ('&' + name[:-1],)
    # All controls, every plane's terminal noncharacters, and Unicode bounds.
    for number in (*range(256), *range(0xfdd0, 0xfdf0), 0xd7ff, 0xd800, 0xdfff,
                   0xe000, 0x110000, 10**100):
        yield 'unescape', (f'&#{number};&#X{number:X}!',)
    for plane in range(17):
        for low_bits in (0xfffd, 0xfffe, 0xffff):
            yield 'unescape', (f'&#x{(plane << 16) + low_bits:x};',)
    for text in ('&#' + '0' * 4298 + '65;', '&#' + '0' * 4299 + '65;',
                 '&#x' + '0' * 6000 + '41;', '&#x' + 'f' * 6000 + ';&amp;'):
        yield 'unescape', (text,)
    rng = random.Random(31410)
    fragments = ('&', '#', 'X', '65', ';', '&not', '&amp;', '&apos', '&madeup;',
                 '\uff11', '\t', '\0', '\u00e9', '\U0001f642', '\udfff', '<', '>', "'", '"')
    for _ in range(250):
        text = ''.join(rng.choices(fragments, k=rng.randrange(1, 24)))
        yield 'unescape', (text,)
        yield 'escape', (text, False)
        yield 'escape', (text, True)


def assertions():
    for name, args in cases():
        expression = f'html.{name}(' + ', '.join(ascii(arg) for arg in args) + ')'
        try:
            expected = getattr(html, name)(*args)
        except ValueError:
            yield (f'try:\n    {expression}\nexcept ValueError:\n    pass\n'
                   'else:\n    raise AssertionError("expected ValueError")')
        else:
            yield f'assert {expression} == {ascii(expected)}'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--vm', type=Path, default=ROOT / 'build-debug/src/clovervm')
    args = parser.parse_args()
    assert sys.version_info[:3] == (3, 14, 10), sys.version
    assert sys.get_int_max_str_digits() == 4300
    assert str(inspect.signature(html.escape)) == '(s, quote=True)'
    assert str(inspect.signature(html.unescape)) == '(s)'
    vm = args.vm.resolve()
    subprocess.run([sys.executable, str(FIXTURE)], check=True)
    subprocess.run([str(vm), str(FIXTURE)], cwd=ROOT, check=True)

    checks = list(assertions())
    with tempfile.TemporaryDirectory(prefix='clover-html-differential-') as directory:
        script = Path(directory) / 'html_batch.py'
        for start in range(0, len(checks), 100):
            script.write_text('import html\n' + '\n'.join(checks[start:start + 100]) + '\n')
            subprocess.run([str(vm), str(script)], cwd=ROOT, check=True)
    print(f'PASS: shared fixture and {len(checks)} CPython differential cases')


if __name__ == '__main__':
    main()
