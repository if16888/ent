#!/usr/bin/env python3
"""Collect comparable, verified local log benchmark observations."""
import argparse
import csv
from collections import defaultdict
from datetime import datetime, timezone
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import statistics
import subprocess
import sys
import tempfile

SCENARIOS = tuple(f"{mode}:{p}:{b}" for mode in ("sync", "buffered")
                  for p in (1, 4) for b in (64, 2048))
INTEGER_FIELDS = (
    "measurement_version", "producers", "body_bytes", "attempts", "accepted",
    "rejected", "errors", "written", "verified", "files", "queue_limit_bytes",
    "queued_after_submit_bytes", "rejected_counter", "flush_batch",
    "flush_interval_ms", "submit_ns", "submit_cpu_ns", "stats_ns",
    "handle_close_ns", "service_close_ns", "close_ns", "drain_ns", "full_ns",
    "full_cpu_ns", "latency_samples", "latency_p50_ns", "latency_p95_ns",
    "latency_p99_ns", "latency_max_ns", "accepted_latency_samples",
    "accepted_latency_p99_ns", "body_bytes_written",
)
RATE_FIELDS = (
    "submit_attempts_per_sec", "submit_accepted_per_sec", "written_per_sec",
    "cpu_ns_per_written", "cpu_ns_per_attempt",
)
FIELDS = ("mode", *INTEGER_FIELDS, *RATE_FIELDS)
SUMMARY_FIELDS = ("written_per_sec", "cpu_ns_per_written",
                  "accepted_latency_p99_ns", "close_ns", "drain_ns",
                  "queued_after_submit_bytes", "submit_attempts_per_sec")


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def parse_case(spec):
    parts = spec.split(":")
    require(len(parts) == 3 and parts[0] in ("sync", "buffered"),
            "scenario must be sync|buffered:producers:body_bytes")
    producers, body = map(int, parts[1:])
    require(1 <= producers <= 16 and body in (64, 2048), "invalid log scenario")
    return parts[0], producers, body


def parse_result(stdout):
    lines = [line for line in stdout.splitlines() if line.startswith("log_measure ")]
    require(len(lines) == 1, "expected one versioned log_measure line")
    fields = {}
    for part in lines[0].split()[1:]:
        name, sep, value = part.partition("=")
        require(sep and name not in fields, "malformed or duplicate metric")
        fields[name] = value
    require(set(fields) == set(FIELDS), "missing or unknown log metrics")
    for k in INTEGER_FIELDS:
        fields[k] = int(fields[k])
    for k in RATE_FIELDS:
        fields[k] = float(fields[k])
        require(math.isfinite(fields[k]), f"non-finite {k}")
    return fields


def rates(m):
    return {
        "submit_attempts_per_sec": 1e9 * m["attempts"] / m["submit_ns"],
        "submit_accepted_per_sec": 1e9 * m["accepted"] / m["submit_ns"],
        "written_per_sec": 1e9 * m["written"] / m["full_ns"],
        "cpu_ns_per_written": (m["full_cpu_ns"] / m["written"]
                               if m["written"] else -1.0),
        "cpu_ns_per_attempt": m["full_cpu_ns"] / m["attempts"],
    }


def validate_result(m, case, records, limit, require_all=True):
    mode, producers, body = case
    require(m["measurement_version"] == 2, "unsupported measurement version")
    require((m["mode"], m["producers"], m["body_bytes"]) == case and
            m["attempts"] == records, "workload mismatch")
    require(m["queue_limit_bytes"] == limit and m["flush_batch"] == 256 and
            m["flush_interval_ms"] == 0, "configuration mismatch")
    require(all(m[k] >= 0 for k in INTEGER_FIELDS if k != "accepted_latency_p99_ns"),
            "negative count/time")
    require(m["errors"] == 0 and m["verified"] == 1 and
            m["accepted"] + m["rejected"] == records and
            m["written"] == m["accepted"] and
            m["body_bytes_written"] == body * m["written"], "record accounting failed")
    require((0 < m["files"] <= m["written"]) if m["written"] else m["files"] == 0,
            "unexpected output file count")
    require(m["rejected_counter"] == m["rejected"] and
            m["queued_after_submit_bytes"] <= limit, "queue accounting failed")
    if mode == "sync":
        require(m["queued_after_submit_bytes"] == 0 and m["rejected"] == 0,
                "unexpected synchronous queue activity")
    if require_all:
        require(m["rejected"] == 0 and m["written"] == records,
                "lossless profile rejected records")
    require(m["submit_ns"] > 0 and m["full_ns"] > 0 and
            m["handle_close_ns"] + m["service_close_ns"] == m["close_ns"] and
            m["stats_ns"] + m["close_ns"] == m["drain_ns"] and
            m["submit_ns"] + m["drain_ns"] == m["full_ns"] and
            m["submit_cpu_ns"] <= m["full_cpu_ns"], "invalid measurement windows")
    require(m["latency_samples"] == records and
            m["accepted_latency_samples"] == m["accepted"] and
            m["latency_p50_ns"] <= m["latency_p95_ns"] <= m["latency_p99_ns"] <=
            m["latency_max_ns"], "latency sample mismatch")
    if m["accepted"]:
        require(0 <= m["accepted_latency_p99_ns"] <= m["latency_max_ns"],
                "invalid accepted P99")
        if m["accepted"] == records:
            require(m["accepted_latency_p99_ns"] == m["latency_p99_ns"],
                    "all-accepted P99 must agree")
    else:
        require(m["accepted_latency_p99_ns"] == -1, "zero accepted P99 must be NA (-1)")
    for key, value in rates(m).items():
        require(math.isclose(m[key], value, rel_tol=1e-12, abs_tol=0.00051),
                f"inconsistent derived metric {key}")
    return m


def rank(values, p):
    return sorted(values)[math.ceil(len(values) * p) - 1]


def describe(values):
    if not values:
        return None
    return {"min": min(values), "median": statistics.median(values),
            "max": max(values), "count": len(values)}


def stats_rows(rows, paired):
    groups = defaultdict(list)
    pairs = defaultdict(dict)
    for row in rows:
        if row["status"] != "ok":
            continue
        metrics = {**row, **rates(row)}
        groups[row["scenario"], row["variant"]].append(metrics)
        pairs[row["scenario"], row["trial"]][row["variant"]] = metrics
    result = {"groups": [], "paired_ratios": []}
    for (scenario, variant), observations in groups.items():
        result["groups"].append({
            "scenario": scenario, "variant": variant,
            **{key: describe([r[key] for r in observations if r[key] >= 0])
               for key in SUMMARY_FIELDS},
        })
    if paired:
        by_case = defaultdict(list)
        for (scenario, trial), versions in pairs.items():
            if set(versions) == {"base", "candidate"}:
                by_case[scenario].append(versions)
        for scenario, observations in by_case.items():
            metrics = {}
            for key in SUMMARY_FIELDS:
                vals = [p["candidate"][key] / p["base"][key]
                        for p in observations
                        if p["base"][key] > 0 and p["candidate"][key] >= 0]
                metrics[key] = {
                    **describe(vals), "p90": rank(vals, .90),
                    "below_one": sum(v < 1 for v in vals),
                    "above_one": sum(v > 1 for v in vals),
                } if vals else None
            result["paired_ratios"].append({"scenario": scenario,
                                             "pairs": len(observations),
                                             **metrics})
    return result


def machine_metadata(root):
    data = {"os": platform.platform(), "machine": platform.machine(),
            "cpu": platform.processor() or None, "logical_cpus": os.cpu_count(),
            "cpu_affinity": sorted(os.sched_getaffinity(0))
            if hasattr(os, "sched_getaffinity") else None,
            "memory_bytes": None, "cpu_quota": None, "memory_limit": None,
            "temp_root": str(root), "filesystem": None}
    if hasattr(os, "sysconf"):
        try:
            data["memory_bytes"] = os.sysconf("SC_PHYS_PAGES") * os.sysconf("SC_PAGE_SIZE")
        except (ValueError, OSError):
            pass
    if sys.platform.startswith("linux"):
        cpuinfo = Path("/proc/cpuinfo")
        if cpuinfo.is_file():
            data["cpu"] = next((line.partition(":")[2].strip()
                                for line in cpuinfo.read_text().splitlines()
                                if line.startswith("model name")), data["cpu"])
        for key, path in (("cpu_quota", "/sys/fs/cgroup/cpu.max"),
                          ("memory_limit", "/sys/fs/cgroup/memory.max")):
            if Path(path).is_file():
                data[key] = Path(path).read_text().strip()
        try:
            data["filesystem"] = subprocess.check_output(
                ["stat", "-f", "-c", "%T", str(root)], text=True).strip()
        except (OSError, subprocess.CalledProcessError):
            pass
    return data


def git_revision():
    try:
        return subprocess.check_output(["git", "rev-parse", "HEAD"],
                                       text=True, stderr=subprocess.DEVNULL).strip()
    except (OSError, subprocess.CalledProcessError):
        return None


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--binary", type=Path, required=True)
    p.add_argument("--candidate", type=Path)
    p.add_argument("--revision")
    p.add_argument("--candidate-revision")
    p.add_argument("--output-dir", type=Path, required=True)
    p.add_argument("--trials", type=int, default=20)
    p.add_argument("--records", type=int, default=20000)
    p.add_argument("--queue-limit-bytes", type=int, default=64 * 1024 * 1024)
    p.add_argument("--scenario", action="append")
    p.add_argument("--temp-root", type=Path, default=Path(tempfile.gettempdir()))
    p.add_argument("--build-info", type=Path, help="JSON build/host metadata to retain")
    p.add_argument("--allow-rejections", action="store_true")
    args = p.parse_args()
    scenarios = args.scenario or list(SCENARIOS)
    try:
        require(1 <= args.trials <= 100 and 100 <= args.records <= 100000,
                "trials must be 1..100 and records 100..100000")
        require(1 <= args.queue_limit_bytes <= 256 * 1024 * 1024, "invalid queue limit")
        require(len(set(scenarios)) == len(scenarios), "duplicate scenarios")
        for spec in scenarios:
            require(args.records % parse_case(spec)[1] == 0, "records must divide evenly")
        binaries = {"base": args.binary.resolve(strict=True)}
        if args.candidate:
            binaries["candidate"] = args.candidate.resolve(strict=True)
        root = args.temp_root.resolve(strict=True)
        require(root.is_dir(), "temp-root must be an existing directory")
        build = json.loads(args.build_info.read_text()) if args.build_info else None
        output = args.output_dir
        output.mkdir(parents=True, exist_ok=False)
    except (OSError, ValueError) as exc:
        p.error(str(exc))
    meta = {**machine_metadata(root),
            "timestamp_utc": datetime.now(timezone.utc).isoformat(),
            "revisions": {"base": args.revision or git_revision(),
                          **({"candidate": args.candidate_revision}
                             if args.candidate else {})},
            "binary_sha256": {k: hashlib.sha256(v.read_bytes()).hexdigest()
                              for k, v in binaries.items()},
            "build": build, "scenarios": scenarios, "trials": args.trials,
            "records": args.records, "queue_limit_bytes": args.queue_limit_bytes,
            "require_all": not args.allow_rejections,
            "order": "odd base-first, even candidate-first" if args.candidate else "base only",
            "warm_cold": "fresh process, fresh handle/directory; no cache eviction; readback after close",
            "percentiles": "nearest rank per call; paired ratios summarize runs, not pooled call latency"}
    (output / "metadata.json").write_text(json.dumps(meta, indent=2) + "\n")
    env = os.environ.copy()
    for key in ("TMPDIR", "TMP", "TEMP"):
        env[key] = str(root)
    planned = args.trials * len(scenarios) * len(binaries)
    rows = []
    failed = False
    with (output / "samples.csv").open("x", newline="") as csvfile, \
         (output / "observations.jsonl").open("x") as raw:
        writer = csv.DictWriter(csvfile, fieldnames=[
            "scenario", "trial", "position", "variant", "status", "invalid_reason", *FIELDS
        ], lineterminator="\n")
        writer.writeheader()
        for spec in scenarios:
            case = parse_case(spec)
            for trial in range(1, args.trials + 1):
                order = list(binaries)
                if trial % 2 == 0:
                    order.reverse()
                for position, variant in enumerate(order, 1):
                    cmd = [str(binaries[variant]), *map(str, case), str(args.records),
                           str(args.queue_limit_bytes)]
                    if not args.allow_rejections:
                        cmd.append("--require-all")
                    row = {"scenario": spec, "trial": trial, "position": position,
                           "variant": variant, "status": "ok", "invalid_reason": ""}
                    stdout = stderr = ""
                    returncode = None
                    try:
                        proc = subprocess.run(cmd, env=env, text=True, capture_output=True, timeout=120)
                        stdout, stderr, returncode = proc.stdout, proc.stderr, proc.returncode
                        if returncode != 0:
                            # Some failed profiles still have verified counts.
                            # Retain any parseable metrics, but never admit them.
                            try:
                                row.update(parse_result(stdout))
                            except ValueError:
                                pass
                            raise ValueError(f"benchmark exit {returncode}")
                        metric = parse_result(stdout)
                        row.update(metric)
                        validate_result(metric, case, args.records, args.queue_limit_bytes,
                                        not args.allow_rejections)
                    except subprocess.TimeoutExpired as exc:
                        stdout = exc.stdout or ""
                        stderr = exc.stderr or ""
                        if isinstance(stdout, bytes):
                            stdout = stdout.decode(errors="replace")
                        if isinstance(stderr, bytes):
                            stderr = stderr.decode(errors="replace")
                        row.update(status="invalid", invalid_reason="benchmark timed out")
                        failed = True
                    except (OSError, ValueError) as exc:
                        row.update(status="invalid", invalid_reason=str(exc))
                        failed = True
                    writer.writerow(row)
                    rows.append(row)
                    raw.write(json.dumps({"scenario": spec, "trial": trial, "variant": variant,
                                          "position": position, "command": cmd,
                                          "returncode": returncode, "stdout": stdout, "stderr": stderr}) + "\n")
                    csvfile.flush()
                    raw.flush()
                    if failed:
                        print(f"INVALID {spec} {trial} {variant}: {row['invalid_reason']}",
                              file=sys.stderr, flush=True)
                        break
                    print(f"{spec} {trial}/{args.trials} {variant}: "
                          f"{row['written_per_sec']:.0f} records/s, "
                          f"CPU {row['cpu_ns_per_written']:.1f} ns/record, "
                          f"close {row['close_ns'] / 1e3:.1f} us", flush=True)
                if failed:
                    break
            if failed:
                break
    summary = {"planned": planned, "completed": len(rows),
               "invalid": sum(r["status"] != "ok" for r in rows),
               "complete": not failed and len(rows) == planned,
               **stats_rows(rows, bool(args.candidate))}
    (output / "summary.json").write_text(json.dumps(summary, indent=2, allow_nan=False) + "\n")
    return 0 if summary["complete"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
