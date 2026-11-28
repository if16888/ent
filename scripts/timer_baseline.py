#!/usr/bin/env python3
"""Repeat timer-scale experiments with machine metadata and auditable raw results.

No third-party dependencies. Percentiles summarize PER-TRIAL metrics, not pooled
callback samples. Do not interpret inter-arrival error as deadline latency.
"""
import argparse
import csv
import datetime
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import shutil
import statistics
import subprocess
import sys

DEFAULT_SCENARIOS = ("ms:1:20", "ms:16:20", "ms:64:20", "ms:128:20", "us:16:1000")
T08_SCENARIOS = tuple(f"us:{count}:{period}" for count in (1, 16, 64)
                      for period in (1000, 20000, 1000000))
DURATION_LIMIT_MS = 120000
P99_MIN_SAMPLES = 100
REQUIRED = (
    "mode", "timers", "period", "duration_ms", "hits", "intervals",
    "abs_interarrival_error_p50_us", "p95_us", "p99_us", "max_us",
    "cpu_process_ms", "wall_ms", "cpu_pct_single_core",
    "threads_before", "threads_active", "threads_after", "ru_maxrss_kib",
    "delete_p50_us", "delete_p95_us", "delete_p99_us", "delete_max_us",
    "timer_close_us",
)
OPTIONAL = ("deadline_lag_p50_us", "deadline_lag_p95_us", "deadline_lag_p99_us")
# Older benchmark binaries and the timerfd prototype emit fewer diagnostics.
SWITCH_FIELDS = ("voluntary_ctxt_switches", "involuntary_ctxt_switches")
MEASUREMENT_FIELDS = (
    "measurement_version", "sampled_hits", "truncated_hits",
    "min_timer_intervals", "delete_samples",
    "steady_wall_ms", "steady_cpu_process_ms", "steady_cpu_pct_single_core",
    "steady_voluntary_ctxt_switches", "steady_involuntary_ctxt_switches",
    "fds_before", "fds_active", "fds_after",
)
DIAGNOSTIC = SWITCH_FIELDS + MEASUREMENT_FIELDS
TIMER_FIELDS = ("timer", "hits", "sampled_hits", "intervals", "delete_ns")
RATES = ("voluntary_ctxt_switches_per_timer_s",
         "steady_voluntary_ctxt_switches_per_timer_s")
METRICS = (
    "abs_interarrival_error_p50_us", "p95_us", "p99_us", "max_us",
    "cpu_pct_single_core", "threads_active", "ru_maxrss_kib",
    "delete_p50_us", "delete_p95_us", "delete_p99_us", "delete_max_us",
    "timer_close_us",
)


def parse_case(spec):
    parts = spec.split(":")
    if len(parts) != 3 or parts[0] not in ("ms", "us"):
        raise ValueError("scenario must be ms|us:timers:period")
    try:
        count, period = map(int, parts[1:])
    except ValueError as exc:
        raise ValueError("scenario timers and period must be integers") from exc
    max_period = 1000000 if parts[0] == "us" else 10000
    if not 1 <= count <= 128 or not 1 <= period <= max_period:
        raise ValueError(
            f"scenario count must be 1..128, period must be 1..{max_period}"
        )
    return parts[0], count, period


def parse_fields(line):
    result = {}
    for part in line.split()[1:]:
        key, sep, value = part.partition("=")
        if not sep or not key or key in result:
            raise ValueError("invalid or duplicate metric: " + part)
        result[key] = value
    return result


def parse_result(stdout):
    lines = [line for line in stdout.splitlines() if line.startswith("timer_scale ")]
    if len(lines) != 1:
        raise ValueError("expected exactly one timer_scale result line")
    result = parse_fields(lines[0])
    if set(result).intersection(MEASUREMENT_FIELDS):
        raise ValueError("versioned fields must be on the timer_measure line")
    extended = [line for line in stdout.splitlines() if line.startswith("timer_measure ")]
    if len(extended) > 1:
        raise ValueError("duplicate timer_measure line")
    if extended:
        fields = parse_fields(extended[0])
        if (not set(fields).issubset(MEASUREMENT_FIELDS) or
                "measurement_version" not in fields):
            raise ValueError("invalid timer_measure fields")
        result.update(fields)
    missing = set(REQUIRED) - set(result)
    if missing:
        raise ValueError("missing timer metrics: " + ", ".join(sorted(missing)))
    for key in REQUIRED:
        if key == "mode":
            if result[key] not in ("ms", "us"):
                raise ValueError("invalid mode")
        else:
            value = float(result[key])
            if not math.isfinite(value):
                raise ValueError("nonfinite metric: " + key)
            result[key] = value
    unknown = set(result) - set(REQUIRED) - set(OPTIONAL) - set(DIAGNOSTIC)
    if unknown:
        raise ValueError("unknown timer metrics: " + ", ".join(sorted(unknown)))
    for key in DIAGNOSTIC:
        if key in result:
            value = float(result[key])
            if not math.isfinite(value) or value < 0:
                raise ValueError("invalid diagnostic metric: " + key)
            result[key] = value
    for key in OPTIONAL:
        if key in result:
            value = float(result[key])
            if not math.isfinite(value) or value < 0:
                raise ValueError("invalid optional metric: " + key)
            result[key] = value
    return result


def rank(values, fraction):
    ordered = sorted(values)
    return ordered[max(0, math.ceil(len(ordered) * fraction) - 1)]


def parse_timer_samples(stdout, metric):
    """Check one observation per timer, including the original Delete duration."""
    lines = [line for line in stdout.splitlines() if line.startswith("timer_sample ")]
    if "measurement_version" not in metric:
        if lines or any(field in metric for field in MEASUREMENT_FIELDS):
            raise ValueError("timer samples require a measurement_version")
        return []
    if metric["measurement_version"] != 2:
        raise ValueError("unsupported measurement_version")
    missing = set(DIAGNOSTIC) - set(metric)
    if missing:
        raise ValueError("missing measurement fields: " + ", ".join(sorted(missing)))
    integers = (
        "timers", "period", "duration_ms", "hits", "intervals",
        "threads_before", "threads_active", "threads_after", "ru_maxrss_kib",
        "sampled_hits", "truncated_hits", "min_timer_intervals", "delete_samples",
        "fds_before", "fds_active", "fds_after",
        *SWITCH_FIELDS, "steady_voluntary_ctxt_switches",
        "steady_involuntary_ctxt_switches",
    )
    if any(metric[field] < 0 for field in REQUIRED if field != "mode"):
        raise ValueError("negative measurement")
    for field in integers:
        if not metric[field].is_integer() or metric[field] < 0:
            raise ValueError("noninteger or negative measurement: " + field)
    if metric["timers"] < 1 or min(metric[field] for field in (
        "threads_before", "threads_active", "threads_after"
    )) < 1:
        raise ValueError("invalid timer or thread count")
    if not (metric["duration_ms"] <= metric["steady_wall_ms"] <= metric["wall_ms"]):
        raise ValueError("invalid steady wall window")
    if metric["steady_cpu_process_ms"] > metric["cpu_process_ms"] or any(
        metric["steady_" + field] > metric[field] for field in SWITCH_FIELDS
    ):
        raise ValueError("steady resource window exceeds full window")
    for prefix in ("", "steady_"):
        cpu = metric[prefix + "cpu_process_ms"]
        wall = metric[prefix + "wall_ms"]
        pct = metric[prefix + "cpu_pct_single_core"]
        # Account for rounding of the emitted millisecond and percentage values.
        expected = 100 * cpu / wall if wall > 0 else 0
        tolerance = 0.005 + (100 + expected) * 0.0005 / max(0.001, wall - 0.0005)
        if wall <= 0 or not math.isclose(pct, expected, rel_tol=0, abs_tol=tolerance):
            raise ValueError("inconsistent CPU percentage: " + prefix)
    for fields in (("abs_interarrival_error_p50_us", "p95_us", "p99_us", "max_us"),
                   ("delete_p50_us", "delete_p95_us", "delete_p99_us", "delete_max_us")):
        values = [metric[field] for field in fields]
        if values != sorted(values):
            raise ValueError("unordered percentiles: " + fields[0])
    if metric["mode"] == "ms":
        if not all(field in metric for field in OPTIONAL):
            raise ValueError("missing millisecond deadline samples")
        values = [metric[field] for field in OPTIONAL]
        if values != sorted(values):
            raise ValueError("unordered deadline percentiles")
    elif any(field in metric for field in OPTIONAL):
        raise ValueError("unexpected microsecond deadline metrics")

    details = []
    for line in lines:
        fields = parse_fields(line)
        if set(fields) != set(TIMER_FIELDS):
            raise ValueError("invalid timer sample fields")
        detail = {field: int(fields[field]) for field in TIMER_FIELDS}
        if (any(value < 0 for value in detail.values()) or
                detail["sampled_hits"] > min(detail["hits"], 8192) or
                detail["intervals"] != max(0, detail["sampled_hits"] - 1)):
            raise ValueError("invalid per-timer counts")
        details.append(detail)
    details.sort(key=lambda detail: detail["timer"])
    count = int(metric["timers"])
    if [detail["timer"] for detail in details] != list(range(count)):
        raise ValueError("missing or duplicate timer samples")
    if (any(sum(detail[field] for detail in details) != metric[field]
            for field in ("hits", "sampled_hits", "intervals")) or
            metric["truncated_hits"] != metric["hits"] - metric["sampled_hits"] or
            metric["min_timer_intervals"] != min(detail["intervals"] for detail in details) or
            metric["delete_samples"] != len(details)):
        raise ValueError("per-timer counts disagree with trial")
    deletes = [detail["delete_ns"] / 1000 for detail in details]
    for field, fraction in (("delete_p50_us", 0.50), ("delete_p95_us", 0.95),
                            ("delete_p99_us", 0.99), ("delete_max_us", 1.0)):
        if not math.isclose(metric[field], rank(deletes, fraction),
                            rel_tol=0, abs_tol=0.0005):
            raise ValueError("per-timer deletion samples disagree with " + field)
    # All Delete operations and Close occur outside the steady wait. The
    # full and steady wall values each round to a thousandth of a millisecond.
    if (sum(detail["delete_ns"] for detail in details) / 1e6 +
            metric["timer_close_us"] / 1000 >
            metric["wall_ms"] - metric["steady_wall_ms"] + 0.001001):
        raise ValueError("Delete and Close exceed non-steady wall time")
    return details


def validate_trial(stdout, metric, case, duration_ms, *, require_current=False, min_intervals=2):
    if (metric["mode"], metric["timers"], metric["period"],
            metric["duration_ms"]) != (*case, duration_ms):
        raise ValueError("binary returned mismatched scenario or duration")
    if require_current and metric.get("measurement_version") != 2:
        raise ValueError("current measurement_version=2 required")
    details = parse_timer_samples(stdout, metric)
    if details:
        if metric["truncated_hits"]:
            raise ValueError("callback sample buffer truncated")
        if metric["min_timer_intervals"] < 2:
            raise ValueError("too few samples for at least one timer")
    if metric["intervals"] < min_intervals:
        raise ValueError(f"too few interval samples (require {min_intervals})")
    return details


def deletion_summary(details):
    values = [detail["delete_ns"] / 1000 for detail in details]
    return {
        "samples": len(values),
        "p99_eligible": len(values) >= P99_MIN_SAMPLES,
        "min": min(values),
        "median": statistics.median(values),
        "p95": rank(values, 0.95),
        "p99": rank(values, 0.99),
        "max": max(values),
    }


def machine_metadata():
    affinity = sorted(os.sched_getaffinity(0)) if hasattr(os, "sched_getaffinity") else []
    meta = {
        "timestamp_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "uname": platform.uname()._asdict(),
        "python": platform.python_version(),
        "cpu_affinity_allowed": affinity,
        "git_sha": None,
        "cpu_cgroup_max": None,
    }
    git = subprocess.run(["git", "rev-parse", "--verify", "HEAD"], text=True,
                         capture_output=True, check=False)
    if git.returncode == 0:
        meta["git_sha"] = git.stdout.strip()
    cpu_max = Path("/sys/fs/cgroup/cpu.max")
    if cpu_max.is_file():
        meta["cpu_cgroup_max"] = cpu_max.read_text(encoding="utf-8").strip()
    return meta


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True,
                        help="path to built bin/perf_timer_scale")
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--trials", type=int, default=20)
    parser.add_argument("--duration-ms", type=int,
                        help="250..120000 ms (default 1500; T08 4000)")
    parser.add_argument("--scenario", action="append",
                        help="repeatable ms|us:timers:period; defaults to five cases")
    parser.add_argument("--profile", choices=("t08",),
                        help="all nine T08 resource cases, 4000 ms, current measurements required")
    parser.add_argument("--min-intervals", type=int,
                        help="require at least this many intervals per trial and current measurements")
    parser.add_argument("--pin-first-allowed", action="store_true",
                        help="pin each process to first available CPU with taskset")
    args = parser.parse_args()

    duration_ms = args.duration_ms if args.duration_ms is not None else (
        4000 if args.profile else 1500)
    if not 1 <= args.trials <= 100 or not 250 <= duration_ms <= DURATION_LIMIT_MS:
        parser.error(f"--trials must be 1..100, --duration-ms must be 250..{DURATION_LIMIT_MS}")
    if args.profile and (args.scenario or duration_ms != 4000):
        parser.error("T08 profile requires all nine cases and 4000 ms")
    if args.min_intervals is not None and args.min_intervals < 2:
        parser.error("--min-intervals must be at least 2")
    require_current = bool(args.profile or args.min_intervals is not None)
    min_intervals = args.min_intervals if args.min_intervals is not None else 2
    try:
        scenarios = [parse_case(x) for x in (
            T08_SCENARIOS if args.profile else args.scenario or DEFAULT_SCENARIOS)]
        if len(set(scenarios)) != len(scenarios):
            raise ValueError("duplicate scenario")
        binary = args.binary.resolve(strict=True)
        if not binary.is_file():
            raise ValueError("--binary must be a file")
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
    meta = machine_metadata()
    cpu = None
    if args.pin_first_allowed:
        if not meta["cpu_affinity_allowed"] or not shutil.which("taskset"):
            parser.error("taskset and CPU affinity support required for pinning")
        cpu = meta["cpu_affinity_allowed"][0]
    meta.update({
        "binary": str(binary), "binary_sha256": hashlib.sha256(binary.read_bytes()).hexdigest(),
        "trials_per_case": args.trials, "duration_ms": duration_ms,
        "scenarios": [":".join(map(str, case)) for case in scenarios],
        "pinned_cpu": cpu,
        "profile": args.profile,
        "min_intervals_per_trial": min_intervals,
        "p99_min_samples": P99_MIN_SAMPLES,
        "require_current_measurement": require_current,
        "percentile_scope": "per_trial (not pooled callbacks)",
        "delete_operation_scope": "all individual Delete operations within a scenario",
        "jitter_definition": "absolute callback inter-arrival error (not deadline latency)",
    })
    args.output_dir.mkdir(parents=True, exist_ok=True)
    if any((args.output_dir / name).exists() for name in (
            "metadata.json", "samples.csv", "timer_samples.csv", "summary.json", "error.txt")):
        parser.error("output directory already contains benchmark evidence; choose a new directory")
    try:
        with (args.output_dir / "metadata.json").open("x", encoding="utf-8") as out:
            json.dump(meta, out, indent=2, ensure_ascii=False, allow_nan=False)
            out.write("\n")
    except FileExistsError:
        parser.error("output directory already contains benchmark evidence; choose a new directory")
    rows = []
    timer_rows = []
    with (args.output_dir / "samples.csv").open("x", newline="", encoding="utf-8") as out, \
            (args.output_dir / "timer_samples.csv").open("x", newline="", encoding="utf-8") as timers_out:
        writer = csv.DictWriter(out, fieldnames=[
            "scenario", "trial", "status", "invalid_reason", *REQUIRED,
            *OPTIONAL, *DIAGNOSTIC, *RATES])
        timer_writer = csv.DictWriter(timers_out, fieldnames=["scenario", "trial", *TIMER_FIELDS])
        writer.writeheader()
        timer_writer.writeheader()
        out.flush()
        timers_out.flush()
        for mode, count, period in scenarios:
            scenario = f"{mode}:{count}:{period}"
            for trial in range(1, args.trials + 1):
                identity = {"scenario": scenario, "trial": trial}
                row = {**identity, "status": "ok"}
                command = (["taskset", "-c", str(cpu)] if cpu is not None else [])
                command += [str(binary), mode, str(count), str(period), str(duration_ms)]
                completed = None
                try:
                    completed = subprocess.run(
                        command, capture_output=True, text=True,
                        timeout=max(60, duration_ms / 1000 + 30), check=False,
                    )
                    if completed.returncode:
                        raise RuntimeError(f"benchmark failed rc={completed.returncode}")
                    metric = parse_result(completed.stdout)
                    row.update(metric)
                    details = validate_trial(completed.stdout, metric, (mode, count, period),
                                             duration_ms, require_current=require_current,
                                             min_intervals=min_intervals)
                    if rows and metric.get("measurement_version") != rows[0].get("measurement_version"):
                        raise ValueError("measurement version changed within dataset")
                    if details:
                        row[RATES[0]] = 1000 * metric["voluntary_ctxt_switches"] / (
                            count * metric["wall_ms"])
                        row[RATES[1]] = 1000 * metric["steady_voluntary_ctxt_switches"] / (
                            count * metric["steady_wall_ms"])
                except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired) as exc:
                    row.update(status="invalid", invalid_reason=str(exc))
                    writer.writerow(row)
                    out.flush()
                    stdout = completed.stdout if completed is not None else getattr(exc, "stdout", "")
                    stderr = completed.stderr if completed is not None else getattr(exc, "stderr", "")
                    (args.output_dir / "error.txt").write_text(
                        f"{scenario} trial {trial}: {exc}\nstdout:\n{stdout}\nstderr:\n{stderr}\n",
                        encoding="utf-8")
                    raise
                writer.writerow(row)
                out.flush()
                detail_rows = [{**identity, **detail} for detail in details]
                timer_writer.writerows(detail_rows)
                timers_out.flush()
                rows.append(row)
                timer_rows.extend(detail_rows)
                print(f"{scenario} trial {trial}/{args.trials} "
                      f"intervals={metric['intervals']:.0f} "
                      f"p99_interarrival_us={metric['p99_us']:.3f} "
                      f"cpu_pct={metric['cpu_pct_single_core']:.2f}", flush=True)

    summaries = {}
    for mode, count, period in scenarios:
        key = f"{mode}:{count}:{period}"
        subset = [row for row in rows if row["scenario"] == key]
        summaries[key] = {}
        for field in (*METRICS, *OPTIONAL, *DIAGNOSTIC, *RATES):
            # The microsecond RT path intentionally has no common deadline
            # instrumentation; preserve a blank CSV column, omit its summary.
            if not all(field in row for row in subset):
                continue
            values = [float(row[field]) for row in subset]
            summaries[key][field] = {
                "min": min(values),
                "median": statistics.median(values),
                "p95_trials": rank(values, 0.95),
                "max": max(values),
            }
        current = all(row.get("measurement_version") == 2 for row in subset)
        summaries[key]["sample_quality"] = {
            "trials": len(subset),
            "min_intervals_per_trial": min(row["intervals"] for row in subset),
            "min_timer_intervals": min(row["min_timer_intervals"] for row in subset)
            if current else None,
            "p99_eligible_trials": sum(row["intervals"] >= P99_MIN_SAMPLES
                                       for row in subset) if current else 0,
        }
        if current:
            summaries[key]["delete_operations_us"] = deletion_summary([
                detail for detail in timer_rows if detail["scenario"] == key])
    with (args.output_dir / "summary.json").open("w", encoding="utf-8") as out:
        json.dump({"metadata": meta, "valid_samples": len(rows), "invalid_samples": 0,
                   "summaries": summaries},
                  out, indent=2, ensure_ascii=False, allow_nan=False)
        out.write("\n")
    print(f"saved {len(rows)} trials to {args.output_dir}", flush=True)


if __name__ == "__main__":
    main()
