"""Compare managed URL splitting, defragmenting and joining with CPython 3.14.10."""

import argparse
from itertools import product
from pathlib import Path
import random
import subprocess
import sys
import tempfile
from urllib import parse


root = Path(__file__).resolve().parents[2]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--vm', type=Path, default=root / 'build-debug/src/clovervm')
args = parser.parse_args()
assert sys.version_info[:3] == (3, 14, 10), sys.version
rng = random.Random(314102)
blocks = []
vm_checks = """\
from urllib import parse

def check_split(url, scheme, fragments, parts, authority, rebuilt, port, invalid_port):
    result = parse.urlsplit(url, scheme, fragments)
    assert result.__class__ is parse.SplitResult
    assert tuple(result) == parts, url
    assert (result.username, result.password, result.hostname) == authority, url
    assert result.geturl() == rebuilt, url
    if invalid_port:
        try:
            result.port
        except ValueError:
            pass
        else:
            assert False, url
    else:
        assert result.port == port, url

def check_unsplit(parts, expected):
    assert parse.urlunsplit(iter(parts)) == expected, parts

def check_defrag(url, parts, rebuilt):
    result = parse.urldefrag(url)
    assert result.__class__ is parse.DefragResult
    assert (result.url, result.fragment) == parts, url
    assert tuple(result) == parts and result.geturl() == rebuilt, url

def check_join(base, url, fragments, expected):
    assert parse.urljoin(base, url, fragments) == expected, (base, url, fragments)
"""


def compare_split(url, scheme='', allow_fragments=True):
    result = parse.urlsplit(url, scheme, allow_fragments)
    if not result.netloc.isascii() or '[' in result.netloc or ']' in result.netloc:
        return
    try:
        port = result.port
    except ValueError:
        port = None
        invalid_port = True
    else:
        invalid_port = False
    authority = (result.username, result.password, result.hostname)
    arguments = (url, scheme, allow_fragments, tuple(result), authority,
                 result.geturl(), port, invalid_port)
    blocks.append('check_split' + ascii(arguments))


for point in range(33):
    ch = chr(point)
    for url, scheme in (
        (ch + 'HTTP://h/has space' + ch, ''),
        ('//h/r', ch + ' HtTp ' + ch),
        ('//User@h/p' + ch + 'side?left' + ch + 'right#frag' + ch, ''),
    ):
        compare_split(url, scheme)

for port in ('', '0', '00080', '65535', '65536', '9' * 60, '0' * 60,
             '+1', '-1', '12:3', '999999999x', '1 ', ' 1', '%31'):
    for netloc in ('HOST:', 'User:Pass@HOST%Zone:', ':'):
        compare_split('//' + netloc + port + '/x?#')

for url in ('', ':x', '1http:x', '\u00e9:x', 'a_b:x', 'A+9.Z-:p',
            'file:///x', '////x', 'http:', 'http:x', 'http:/x', 'http://',
            '\x7fhttp://h', '\u00a0http://h', '//host#f?g', '//host?#',
            'a?b#c?d', '%2F%2F', '/\u6f22?\u2100#\u00e9'):
    for scheme, fragments in product(('', 'HTTP', 'http', ' \tcustom \r'), (True, False)):
        compare_split(url, scheme, fragments)

for _ in range(300):
    prefix = rng.choice(('', 'http:', 'foo:', 'HTTP://', '//', 'foo://', 'file:///'))
    url = prefix + ''.join(rng.choices('aZ09:/@.?#%; \r\n\t\u00e9', k=rng.randrange(24)))
    compare_split(url, rng.choice(('', 'HtTp', 'wss')), rng.choice((True, False)))

for scheme, netloc, path in product(
    ('', 'http', 'HTTP', 'file', 'git+ssh', 'itms-services', 'custom'),
    ('', 'Host', 'u@Host:bad', '[::1]', '\u00e9'),
    ('', 'relative', '/absolute', '//double'),
):
    for suffix in (('', ''), ('q=%2F', '\u6f22')):
        parts = (scheme, netloc, path) + suffix
        expected = parse.urlunsplit(iter(parts))
        blocks.append('check_unsplit' + ascii((parts, expected)))

for prefix, query, fragment in product(
    ('', 'HTTP:', 'HTTP:/x', 'HTTP://', 'HTTP://HoSt/a', ' \tHTTP://h/\n',
     '//', '///', '////x', 'FOO:///x', '/\u6f22', 'a%23b'),
    ('', '?', '?x=%23'),
    ('', '#', '#f', '##', '#f#?\u00e9'),
):
    url = prefix + query + fragment
    result = parse.urldefrag(url)
    blocks.append('check_defrag' + ascii((url, tuple(result), result.geturl())))

def compare_join(base, url, allow_fragments):
    expected = parse.urljoin(base, url, allow_fragments)
    blocks.append('check_join' + ascii((base, url, allow_fragments, expected)))


for base, url, allow_fragments in product(
    ('', 'http://H/a/b;p?q#f', 'http://H/a//b/', 'http:', 'http://',
     'file:///a/b', 'file:/a/b', 'git://H/a', 'gopher://H/a', 'ws://H/a',
     'custom://H/a', '//H/a/b', 'a/b', '/a/b', '//'),
    ('', ' \r\t', '?', '#', '?#', '#f?g', '?q#', '//', '//?#', '//V:bad/a/..?#',
     '///a//b/../.', '////a', '/a//b/.', './x', '../../x', 'a//./b/..',
     '%2e/%2E%2E', '/\u00e9#\u6f22', ';x', 'http:', 'http:./q', 'file:/q',
     'git:./q', 'gopher:./q', 'ws:./q', 'custom:./q', ' HTTPS://V/a/../b?#\n'),
    (True, False),
):
    compare_join(base, url, allow_fragments)

with tempfile.TemporaryDirectory(prefix='clover-url-split-') as directory:
    script = Path(directory) / 'batch.py'
    # Keep generated scripts within the VM's constant-table limit.
    batch_size = 24
    for offset in range(0, len(blocks), batch_size):
        batch = blocks[offset:offset + batch_size]
        script.write_text(vm_checks + '\n' + '\n'.join(batch) + '\n', encoding='ascii')
        subprocess.run([str(args.vm.resolve()), str(script)], cwd=root, check=True)

print(f'PASS: {len(blocks)} URL split, reconstruction, defrag and join cases against CPython 3.14.10')
