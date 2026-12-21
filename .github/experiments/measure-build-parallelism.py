"""Compare fresh builds on one GitHub-hosted runner in the given order."""

import json
import os
from pathlib import Path
import subprocess
import tempfile
import time

GIB = 1024**3
CGROUP_ROOT = Path("/sys/fs/cgroup")


def counters(path):
    if not path.exists():
        return {}
    return {
        key: int(value)
        for key, value, *_ in map(str.split, path.read_text().splitlines())
    }


def memory_groups():
    for line in Path("/proc/self/cgroup").read_text().splitlines():
        if line.startswith("0::"):
            group = CGROUP_ROOT / line.removeprefix("0::/")
            return [
                path
                for path in (group, *group.parents)
                if path.is_relative_to(CGROUP_ROOT)
                and (path / "memory.current").exists()
            ]
    return []


def gib(value):
    return round(value / GIB, 3)


def measure(build, jobs, env, groups):
    limits = {
        group: int(limit)
        for group in groups
        if (limit := (group / "memory.max").read_text().strip()) != "max"
    }
    oom_counters = [(group / "memory.events", ("oom", "oom_kill")) for group in groups]
    oom_counters.append((Path("/proc/vmstat"), ("oom_kill",)))
    previous = {path: counters(path) for path, _ in oom_counters}
    min_available = float("inf")
    min_headroom = {group: float("inf") for group in limits}
    peak_usage = {group: 0 for group in groups}
    start = time.monotonic()
    with subprocess.Popen(
        ["cmake", "--build", str(build), "--parallel", str(jobs)], env=env
    ) as build_process:
        while True:
            available = counters(Path("/proc/meminfo"))["MemAvailable:"] * 1024
            min_available = min(min_available, available)
            for group in groups:
                current = int((group / "memory.current").read_text())
                peak_usage[group] = max(peak_usage[group], current)
                if group in limits:
                    min_headroom[group] = min(min_headroom[group], limits[group] - current)
            try:
                status = build_process.wait(timeout=0.5)
                break
            except subprocess.TimeoutExpired:
                pass
    duration = time.monotonic() - start
    events = {}
    for path, keys in oom_counters:
        current = counters(path)
        delta = {key: current.get(key, 0) - previous[path].get(key, 0) for key in keys}
        if any(delta.values()):
            events[str(path)] = delta
    return {
        "seconds": round(duration, 3),
        "exit_code": status,
        "min_available_gib": gib(min_available),
        "peak_cgroup_gib": {str(group): gib(value) for group, value in peak_usage.items()},
        "min_cgroup_headroom_gib": {
            str(group): gib(value) for group, value in min_headroom.items()
        },
        "oom_events": events,
    }


def main():
    build_type = os.environ["BUILD_TYPE"]
    order = tuple(map(int, os.environ["BUILD_ORDER"].split()))
    assert build_type in {"Debug", "Release"} and sorted(order) == [2, 4]
    head = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    groups = memory_groups()
    print(
        "RUNNER",
        json.dumps({
            "head": head,
            "build_type": build_type,
            "order": order,
            "affinity_cpus": len(os.sched_getaffinity(0)),
            "mem_total_gib": gib(counters(Path("/proc/meminfo"))["MemTotal:"] * 1024),
            "cgroup_memory_limits": {
                str(group): (group / "memory.max").read_text().strip()
                for group in groups
            },
        }),
        flush=True,
    )
    subprocess.run(["clang++-22", "--version"], check=True)
    results = []
    for jobs in order:
        with tempfile.TemporaryDirectory(dir=os.environ["RUNNER_TEMP"]) as scratch:
            scratch = Path(scratch)
            build = scratch / "build"
            env = os.environ | {"CCACHE_DIR": str(scratch / "ccache")}
            subprocess.run(
                [
                    "cmake", "-S", ".", "-B", str(build), "-G", "Ninja",
                    "-DCMAKE_C_COMPILER=clang-22",
                    "-DCMAKE_CXX_COMPILER=clang++-22",
                    f"-DCMAKE_BUILD_TYPE={build_type}",
                ],
                env=env,
                check=True,
            )
            result = {"jobs": jobs, **measure(build, jobs, env, groups)}
            results.append(result)
            print("RESULT", json.dumps(result), flush=True)
    print(
        "PAIR",
        json.dumps({"head": head, "build_type": build_type, "order": order, "results": results}),
        flush=True,
    )
    return int(any(result["exit_code"] for result in results))


if __name__ == "__main__":
    raise SystemExit(main())
