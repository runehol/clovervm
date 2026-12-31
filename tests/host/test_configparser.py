"""Compare the managed INI reader with CPython 3.14.10."""

import argparse
import itertools
from pathlib import Path
import random
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
FIXTURES = (
    ROOT / "tests/python/test_configparser.py",
    ROOT / "tests/python/test_configparser_callbacks.py",
    ROOT / "tests/python/test_configparser_interpolation.py",
)

SNAPSHOT = '''
import configparser

def snapshot(config, inputs, file):
    parser = configparser.RawConfigParser({"base": "default", "shared": "from defaults"}, **config)
    outcomes = []
    for text in inputs:
        try:
            if file:
                parser.read_file(text, "layer")
            else:
                parser.read_string(text, "layer")
        except configparser.Error as error:
            outcomes.append((
                error.__class__.__name__, error.args, str(error),
                getattr(error, "errors", None),
            ))
        else:
            outcomes.append(None)
    state = []
    for section in parser.sections():
        options = parser.options(section)
        values = []
        for option in options:
            values.append(parser.get(section, option))
        state.append((section, options, values, parser.items(section)))
    return outcomes, list(parser.defaults().items()), state
'''


def cases():
    yield ({}, ["[s]\nx=1\r[s]\ry=2", "[s]\nx=updated\r\nY=2\r\n"], False)
    yield ({}, [["[s]\r\n", "=blank option", "  tail", "test=ok"]], True)
    # Earlier prefixes can extend past a later prefix already encountered.
    yield ({"inline_comment_prefixes": ("#", "a #")}, [["[s]", "key=x a #long"]], True)
    for delimiters, inline, strict, empty, valueless in itertools.product(
        (("=", ":"), (":=", ":"), ("=", "=>"), ("=>", "=")),
        (None, ("#", ";"), ("#;", "#")),
        (False, True),
        (False, True),
        (False, True),
    ):
        config = {
            "delimiters": delimiters, "inline_comment_prefixes": inline,
            "strict": strict, "empty_lines_in_values": empty, "allow_no_value": valueless,
        }
        for rows in (
            ["[DEFAULT]", "shared:=first", "[DEFAULT]", "second=2", "[Section]",
             "flag", "", "  continued", "other=>v#literal", "  [continuation] # comment"],
            ["[s]", "a=x", "; comment", "bad?", "\t  continuation",
             "a=>another", "[d] trailing", "b=b"],
            [" #first", "without=section", "[unused]"],
            ["[s]", "mixed:=b", "", "  c#;d", "  [m] ; e", "last:off", "[s]", "FINAL=ignored"],
        ):
            yield (config, [rows, ["[s]", "SHARED=another", "[Section]", "flag=yes"]], True)

    rng = random.Random(31410)
    fragments = [
        "", " ", "a", "three words", "Inside", ":", "=", "=>", "#", ";", "\r",
        "a #", "x#y", "a=b", "a:=b", "[last] trailing", "[é]",
    ]
    for _ in range(250):
        rows = ["[s]"]
        for _ in range(rng.randrange(1, 14)):
            rows.append(rng.choice(("", "", "  ", "\t")) + "".join(
                rng.choices(fragments, k=rng.randrange(1, 5))
            ))
        yield (
            {"allow_no_value": rng.choice((False, True)),
             "inline_comment_prefixes": rng.choice((None, ("#", "a #")))},
            [rows], True,
        )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--vm", type=Path, default=ROOT / "build-debug/src/clovervm")
    args = parser.parse_args()
    assert sys.version_info[:3] == (3, 14, 10), sys.version
    vm = args.vm.resolve()
    for fixture in FIXTURES:
        subprocess.run([sys.executable, str(fixture)], check=True)
        subprocess.run([str(vm), str(fixture)], cwd=ROOT, check=True)

    namespace = {}
    exec(SNAPSHOT, namespace)
    assertions = []
    for case in cases():
        expected = namespace["snapshot"](*case)
        arguments = ", ".join(ascii(argument) for argument in case)
        index = len(assertions)
        assertions.append(
            f"assert snapshot({arguments}) == {ascii(expected)}, 'differential case {index}'"
        )
    with tempfile.TemporaryDirectory(prefix="clover-configparser-") as directory:
        script = Path(directory) / "compare.py"
        # Keep generated modules within the VM's per-code-object constant table.
        batch_size = 12
        for start in range(0, len(assertions), batch_size):
            script.write_text(SNAPSHOT + "\n".join(assertions[start:start + batch_size]) + "\n")
            subprocess.run([str(vm), str(script)], cwd=ROOT, check=True)
    print(f"PASS: shared fixtures and {len(assertions)} CPython differential cases")


if __name__ == "__main__":
    main()
