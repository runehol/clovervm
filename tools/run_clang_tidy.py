#!/usr/bin/env python3
"""Run CloverVM's advisory clang-tidy checks against CMake compile databases."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import subprocess


ROOT = Path(__file__).resolve().parents[1]
SOURCE_DIRS = ("src", "include", "stdlib", "tests", "benchmark", "tools")
CXX_SUFFIXES = {".cc", ".cpp", ".cxx"}
WARNING = re.compile(r"^.+:\d+:\d+: warning: ", re.MULTILINE)


def translation_units(build_dir: Path) -> list[Path]:
    database = build_dir / "compile_commands.json"
    entries = json.loads(database.read_text(encoding="utf-8"))
    sources = set()
    for entry in entries:
        source = (Path(entry["directory"]) / entry["file"]).resolve()
        if source.suffix in CXX_SUFFIXES and source.is_relative_to(ROOT):
            if source.relative_to(ROOT).parts[0] in SOURCE_DIRS:
                sources.add(source)
    if not sources:
        raise ValueError(f"{database} contains no first-party C++ translation units")
    return sorted(sources)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "build_dirs", nargs="*", type=Path, default=[ROOT / "build-debug"],
        help="CMake build directories with compile_commands.json (default: build-debug)",
    )
    parser.add_argument("--clang-tidy", default="clang-tidy", help="clang-tidy executable")
    parser.add_argument("-j", "--jobs", type=int, default=min(6, os.cpu_count() or 1))
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")

    config = f"--config-file={ROOT / '.clang-tidy'}"
    header_filter = f"--header-filter=^{re.escape(str(ROOT))}/({'|'.join(SOURCE_DIRS)})/"
    try:
        units = [
            (build_dir, source)
            for build_dir in dict.fromkeys(path.resolve() for path in args.build_dirs)
            for source in translation_units(build_dir)
        ]
        verified = subprocess.run([args.clang_tidy, config, "--verify-config"])
    except (OSError, ValueError, KeyError, TypeError) as exc:
        parser.error(str(exc))
    if verified.returncode:
        return 1

    def check(unit: tuple[Path, Path]) -> subprocess.CompletedProcess:
        build_dir, source = unit
        return subprocess.run(
            [
                args.clang_tidy, "-p", str(build_dir), config, header_filter,
                "--quiet", "--use-color=false", str(source),
            ],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, errors="replace",
        )

    print(f"Checking {len(units)} C++ translation units.", flush=True)
    warnings = set()
    failed = 0
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for (build_dir, source), result in zip(units, pool.map(check, units)):
            if result.returncode:
                failed += 1
                print(f"clang-tidy failed for {source.relative_to(ROOT)} using {build_dir}.")
                print(result.stdout, end="")
                continue
            starts = [match.start() for match in WARNING.finditer(result.stdout)]
            for start, end in zip(starts, starts[1:] + [len(result.stdout)]):
                diagnostic = result.stdout[start:end]
                headline = diagnostic.splitlines()[0]
                if headline not in warnings:
                    warnings.add(headline)
                    print(diagnostic, end="")

    print(f"{len(warnings)} unique advisory warnings. {failed} translation units failed.")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
