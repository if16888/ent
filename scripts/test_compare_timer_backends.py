#!/usr/bin/env python3
"""Regression checks for paired timer measurements using deterministic fake binaries.

The tests exercise collector semantics, not real timer accuracy or latency.
"""
import csv
import json
import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from timer_baseline import (
    DIAGNOSTIC, MEASUREMENT_FIELDS, OPTIONAL, REQUIRED, SWITCH_FIELDS, T08_SCENARIOS, deletion_summary,
    parse_result, validate_trial,
)
from compare_timer_backends import check_cpu_quota_capacity
from review_timerfd_fourcpu import audit_pair


SCRIPT = Path(__file__).with_name("compare_timer_backends.py")
BASELINE = Path(__file__).with_name("timer_baseline.py")


def measurement(mode, count, period, duration, hits=3):
    details = [
        {"timer": i, "hits": hits, "sampled_hits": hits,
         "intervals": hits - 1, "delete_ns": (i + 1) * 1000}
        for i in range(count)
    ]
    metric = {
        "mode": mode, "timers": count, "period": period, "duration_ms": duration,
        "hits": count * hits, "intervals": count * (hits - 1),
        "abs_interarrival_error_p50_us": 1, "p95_us": 2, "p99_us": 3, "max_us": 4,
        "cpu_process_ms": (duration + 100) / 10, "wall_ms": duration + 100,
        "cpu_pct_single_core": 10, "threads_before": 1,
        "threads_active": 1 + count * (2 if mode == "us" else 1), "threads_after": 1,
        "ru_maxrss_kib": 1000, "delete_p50_us": math.ceil(count * 0.5),
        "delete_p95_us": math.ceil(count * 0.95), "delete_p99_us": math.ceil(count * 0.99),
        "delete_max_us": count, "timer_close_us": 1,
        "voluntary_ctxt_switches": 200, "involuntary_ctxt_switches": 20,
        "measurement_version": 2, "sampled_hits": count * hits, "truncated_hits": 0,
        "min_timer_intervals": hits - 1, "delete_samples": count,
        "steady_wall_ms": duration, "steady_cpu_process_ms": duration / 20,
        "steady_cpu_pct_single_core": 5, "steady_voluntary_ctxt_switches": 100,
        "steady_involuntary_ctxt_switches": 10,
        "fds_before": 3, "fds_active": 3, "fds_after": 3,
    }
    if mode == "ms":
        metric.update(dict(zip(OPTIONAL, (1, 2, 3))))
    return metric, details


def measurement_output(metric, details):
    original = {field: value for field, value in metric.items()
                if field not in MEASUREMENT_FIELDS}
    extended = {field: value for field, value in metric.items()
                if field in MEASUREMENT_FIELDS}
    records = [("timer_scale", original), *(("timer_sample", detail) for detail in details)]
    if extended:
        records.append(("timer_measure", extended))
    return "\n".join(
        prefix + " " + " ".join(f"{key}={value}" for key, value in record.items())
        for prefix, record in records)


class BaselineMeasurementTests(unittest.TestCase):
    def setUp(self):
        self.case = ("us", 2, 1000000)
        self.metric, self.details = measurement(*self.case, 4000)

    def validate(self, **kwargs):
        output = measurement_output(self.metric, self.details)
        return validate_trial(output, parse_result(output), self.case, 4000, **kwargs)

    def test_valid_measurement_and_tail_sample_floor(self):
        self.assertEqual(self.validate(require_current=True), self.details)
        with self.assertRaisesRegex(ValueError, "require 100"):
            self.validate(min_intervals=100)

    def test_versioned_output_keeps_legacy_primary_line(self):
        output = measurement_output(self.metric, self.details)
        primary = next(line for line in output.splitlines() if line.startswith("timer_scale "))
        keys = {field.partition("=")[0] for field in primary.split()[1:]}
        self.assertEqual(keys, set(REQUIRED + SWITCH_FIELDS))
        extended = next(line for line in output.splitlines() if line.startswith("timer_measure "))
        with self.assertRaisesRegex(ValueError, "duplicate timer_measure"):
            parse_result(output + "\n" + extended)

    def test_missing_fields_and_wrong_measurement_window(self):
        for field in DIAGNOSTIC:
            with self.subTest(field=field):
                saved = self.metric.pop(field)
                with self.assertRaises(ValueError):
                    self.validate(require_current=True)
                self.metric[field] = saved
        for field, value in (
            ("duration_ms", 4001), ("steady_wall_ms", 3999),
            ("steady_wall_ms", 4101), ("steady_cpu_process_ms", 411),
            ("steady_voluntary_ctxt_switches", 201),
            ("cpu_pct_single_core", 100), ("voluntary_ctxt_switches", -1),
        ):
            with self.subTest(field=field, value=value):
                saved = self.metric[field]
                self.metric[field] = value
                with self.assertRaises(ValueError):
                    self.validate()
                self.metric[field] = saved

    def test_incomplete_or_duplicate_timer_details(self):
        saved = self.details.pop()
        with self.assertRaisesRegex(ValueError, "missing or duplicate"):
            self.validate()
        self.details.append(dict(self.details[0]))
        with self.assertRaisesRegex(ValueError, "missing or duplicate"):
            self.validate()
        self.details[-1] = saved
        self.metric["hits"] += 1
        with self.assertRaisesRegex(ValueError, "disagree with trial"):
            self.validate()

    def test_insufficient_single_timer_with_enough_aggregate_samples(self):
        self.details[0].update(hits=2, sampled_hits=2, intervals=1)
        self.metric.update(hits=5, sampled_hits=5, intervals=3, min_timer_intervals=1)
        with self.assertRaisesRegex(ValueError, "at least one timer"):
            self.validate()

    def test_truncation_is_rejected_even_with_valid_counts(self):
        self.details[0].update(hits=8193, sampled_hits=8192, intervals=8191)
        self.metric.update(hits=8196, sampled_hits=8195, intervals=8193,
                           truncated_hits=1)
        with self.assertRaisesRegex(ValueError, "sample buffer truncated"):
            self.validate()

    def test_delete_quantiles_checked_against_raw_observations(self):
        self.metric["delete_p50_us"] = 2
        with self.assertRaisesRegex(ValueError, "deletion samples disagree"):
            self.validate()

    def test_delete_and_close_fit_outside_steady_window(self):
        self.metric["timer_close_us"] = 101000
        with self.assertRaisesRegex(ValueError, "exceed non-steady"):
            self.validate()

    def test_pooled_delete_p99_uses_individual_operations(self):
        values = list(range(1, 128)) + [10000]
        stats = deletion_summary([{"delete_ns": value * 1000} for value in values])
        self.assertEqual(stats["samples"], 128)
        self.assertEqual(stats["p99"], 127)
        self.assertEqual(stats["max"], 10000)
        self.assertTrue(stats["p99_eligible"])
        short = deletion_summary([{"delete_ns": 1}, {"delete_ns": 2000}])
        self.assertFalse(short["p99_eligible"])
        self.assertEqual(short["p99"], short["max"])


class BaselineCollectorTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def fake_binary(self, *, old=False, wrong_duration=False, hits=3):
        path = self.root / "fake_timer"
        module_dir = str(Path(__file__).resolve().parent)
        code = (
            "#!/usr/bin/env python3\n"
            "import sys\n"
            f"sys.path.insert(0, {module_dir!r})\n"
            "from test_compare_timer_backends import measurement, measurement_output, REQUIRED, OPTIONAL\n"
            "mode, timers, period, duration = sys.argv[1:]\n"
            f"metric, details = measurement(mode, int(timers), int(period), int(duration), {hits})\n"
            + ("metric['duration_ms'] += int(mode == 'us')\n" if wrong_duration else "")
            + ("metric = {k: v for k, v in metric.items() if k in REQUIRED or k in OPTIONAL}\n"
               "details = []\n" if old else "")
            + "print(measurement_output(metric, details))\n"
        )
        path.write_text(code, encoding="utf-8")
        path.chmod(0o755)
        return path

    def collect(self, binary, *extra):
        return subprocess.run(
            [sys.executable, str(BASELINE), "--binary", str(binary),
             "--output-dir", str(self.root / "out"), "--trials", "1", *extra],
            text=True, capture_output=True, timeout=30, check=False)

    def csv_rows(self, name):
        with (self.root / "out" / name).open(newline="") as source:
            return list(csv.DictReader(source))

    def test_t08_resource_profile_has_all_nine_cases(self):
        result = self.collect(self.fake_binary(), "--profile", "t08")
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads((self.root / "out" / "summary.json").read_text())
        self.assertEqual(report["metadata"]["scenarios"], list(T08_SCENARIOS))
        self.assertEqual(report["valid_samples"], 9)
        self.assertEqual(report["invalid_samples"], 0)
        self.assertEqual(len(self.csv_rows("timer_samples.csv")), 3 * (1 + 16 + 64))
        row = self.csv_rows("samples.csv")[0]
        self.assertEqual(float(row["steady_voluntary_ctxt_switches_per_timer_s"]), 25)
        self.assertAlmostEqual(float(row["voluntary_ctxt_switches_per_timer_s"]), 200 / 4.1)
        short = report["summaries"]["us:1:1000000"]
        self.assertEqual(short["sample_quality"]["p99_eligible_trials"], 0)
        self.assertFalse(short["delete_operations_us"]["p99_eligible"])
        many = report["summaries"]["us:64:1000000"]
        self.assertEqual(many["sample_quality"]["p99_eligible_trials"], 1)
        self.assertEqual(many["delete_operations_us"]["samples"], 64)

    def test_long_window_and_strict_sample_minimum(self):
        result = self.collect(self.fake_binary(hits=101), "--duration-ms", "105000",
                              "--scenario", "us:1:1000000", "--min-intervals", "100")
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads((self.root / "out" / "summary.json").read_text())
        self.assertEqual(report["summaries"]["us:1:1000000"]["sample_quality"]
                         ["p99_eligible_trials"], 1)

    def test_old_binary_remains_usable_but_cannot_supply_strict_evidence(self):
        binary = self.fake_binary(old=True)
        result = self.collect(binary, "--scenario", "ms:1:20")
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads((self.root / "out" / "summary.json").read_text())
        self.assertIsNone(report["summaries"]["ms:1:20"]["sample_quality"]["min_timer_intervals"])
        self.assertEqual(self.csv_rows("timer_samples.csv"), [])
        self.root = self.root / "strict"
        self.root.mkdir()
        result = self.collect(self.fake_binary(old=True), "--profile", "t08")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("measurement_version=2 required", result.stderr)
        self.assertFalse((self.root / "out" / "summary.json").exists())

    def test_invalid_attempt_preserves_preceding_evidence(self):
        result = self.collect(self.fake_binary(wrong_duration=True),
                              "--scenario", "ms:1:20", "--scenario", "us:1:1000")
        self.assertNotEqual(result.returncode, 0)
        out = self.root / "out"
        rows = self.csv_rows("samples.csv")
        self.assertEqual([row["status"] for row in rows], ["ok", "invalid"])
        self.assertIn("mismatched scenario or duration", rows[1]["invalid_reason"])
        self.assertEqual(len(self.csv_rows("timer_samples.csv")), 1)
        self.assertTrue((out / "metadata.json").exists())
        self.assertIn("timer_scale", (out / "error.txt").read_text())
        self.assertFalse((out / "summary.json").exists())

    def test_existing_evidence_is_preserved(self):
        binary = self.fake_binary()
        result = self.collect(binary, "--scenario", "ms:1:20")
        self.assertEqual(result.returncode, 0, result.stderr)
        summary = self.root / "out" / "summary.json"
        saved = summary.read_bytes()
        result = self.collect(binary, "--scenario", "us:1:1000")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("already contains benchmark evidence", result.stderr)
        self.assertEqual(summary.read_bytes(), saved)

    def test_concurrent_collectors_cannot_mix_evidence(self):
        binary = self.fake_binary()
        command = [sys.executable, str(BASELINE), "--binary", str(binary),
                   "--output-dir", str(self.root / "out"), "--trials", "1"]
        processes = [subprocess.Popen(command + ["--scenario", scenario],
                                      text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                     for scenario in ("ms:1:20", "us:1:1000")]
        for process in processes:
            process.communicate(timeout=30)
        self.assertEqual(sum(process.returncode == 0 for process in processes), 1)
        out = self.root / "out"
        metadata = json.loads((out / "metadata.json").read_text())
        summary = json.loads((out / "summary.json").read_text())
        self.assertEqual(metadata, summary["metadata"])
        self.assertEqual(metadata["scenarios"], [self.csv_rows("samples.csv")[0]["scenario"]])

    def test_t08_cannot_silently_select_partial_matrix(self):
        binary = self.fake_binary()
        for extra in (("--scenario", "us:1:1000"), ("--duration-ms", "1500")):
            with self.subTest(extra=extra):
                result = self.collect(binary, "--profile", "t08", *extra)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("all nine cases and 4000 ms", result.stderr)


class PairedTimerCollectorTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def fake_binary(self, name, p99, lag, omit_deadline=False):
        path = self.root / name
        fields = {field: "1" for field in REQUIRED if field not in (
            "mode", "timers", "period", "duration_ms"
        )}
        fields.update({
            "hits": "10", "intervals": "9", "p99_us": str(p99),
        })
        deadline = {field: str(lag) for field in OPTIONAL}
        code = (
            "#!/usr/bin/env python3\n"
            "import sys\n"
            "mode, timers, period, duration = sys.argv[1:]\n"
            f"metrics = {fields!r}\n"
            f"lag_metrics = {deadline!r}\n"
            "metrics.update(mode=mode, timers=timers, period=period, duration_ms=duration)\n"
            + ("" if omit_deadline else "if mode == 'ms': metrics.update(lag_metrics)\n")
            + "print('timer_scale ' + ' '.join(f'{key}={value}' for key, value in metrics.items()))\n"
        )
        path.write_text(code, encoding="utf-8")
        path.chmod(0o755)
        return path

    def collect(self, legacy, timerfd, *extra):
        return subprocess.run(
            [sys.executable, str(SCRIPT), "--legacy-bin", str(legacy),
             "--prototype-bin", str(timerfd), "--output-dir", str(self.root / "out"),
             "--trials", "2", "--duration-ms", "250", *extra],
            text=True, capture_output=True, timeout=30, check=False,
        )

    def test_deadline_p99_pairs_and_uninstrumented_us_mode(self):
        legacy = self.fake_binary("legacy", 110, 130)
        timerfd = self.fake_binary("timerfd", 70, 80)
        result = self.collect(legacy, timerfd, "--scenario", "ms:1:20",
                              "--scenario", "us:1:1000")
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads((self.root / "out" / "summary.json").read_text())
        ms = report["summaries"]["ms:1:20"]
        self.assertEqual(ms["paired_p99"]["timerfd_better_runs"], 2)
        self.assertEqual(ms["paired_deadline_lag_p99"]["timerfd_better_runs"], 2)
        self.assertEqual(ms["paired_deadline_lag_p99"]["total_pairs"], 2)
        self.assertEqual(ms["legacy"]["deadline_lag_p99_us"]["median"], 130)
        self.assertNotIn("paired_deadline_lag_p99", report["summaries"]["us:1:1000"])
        self.assertEqual(report["metadata"]["benchmark_affinity_mode"],
                         "inherited_full_allowed")
        with (self.root / "out" / "paired_samples.csv").open(newline="") as source:
            rows = list(csv.DictReader(source))
        self.assertEqual(len(rows), 8)
        self.assertEqual({r["position"] for r in rows}, {"1", "2"})

    def test_missing_legacy_deadline_is_rejected(self):
        legacy = self.fake_binary("legacy", 110, 130, omit_deadline=True)
        timerfd = self.fake_binary("timerfd", 70, 80)
        result = self.collect(legacy, timerfd, "--scenario", "ms:1:20")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("missing deadline_lag_", result.stderr)
        self.assertTrue((self.root / "out" / "error.txt").exists())
        self.assertFalse((self.root / "out" / "summary.json").exists())

    def test_version_two_ent_and_old_timerfd_remain_compatible(self):
        metric, details = measurement("ms", 1, 20, 250)
        legacy = self.root / "current"
        legacy.write_text("#!/usr/bin/env python3\nprint(" +
                          repr(measurement_output(metric, details)) + ")\n")
        legacy.chmod(0o755)
        timerfd = self.fake_binary("timerfd", 70, 80)
        result = self.collect(legacy, timerfd, "--scenario", "ms:1:20")
        self.assertEqual(result.returncode, 0, result.stderr)
        with (self.root / "out" / "paired_samples.csv").open(newline="") as source:
            rows = list(csv.DictReader(source))
        self.assertEqual({row["measurement_version"] for row in rows
                          if row["backend"] == "legacy"}, {"2.0"})
        self.assertEqual({row["measurement_version"] for row in rows
                          if row["backend"] == "timerfd"}, {""})

    def test_cgroup_quota_capacity_is_fail_closed(self):
        # V2 cgroup: max permits the full requested CPU count. A finite
        # quota must cover all four cores for this acceptance experiment.
        self.assertIsNone(check_cpu_quota_capacity("max 100000", 4))
        self.assertEqual(check_cpu_quota_capacity("400000 100000", 4), 4)
        self.assertEqual(check_cpu_quota_capacity("80000 20000", 4), 4)
        with self.assertRaisesRegex(ValueError, "only 3.000 cores"):
            check_cpu_quota_capacity("300000 100000", 4)
        for value in (None, "bad", "max", "nan 100000", "400000 0", "0 100000"):
            with self.subTest(cpu_max=value):
                with self.assertRaises(ValueError):
                    check_cpu_quota_capacity(value, 4)

    def test_cgroup_quota_capacity_needs_explicit_affinity_gate(self):
        legacy = self.fake_binary("legacy", 110, 130)
        timerfd = self.fake_binary("timerfd", 70, 80)
        result = self.collect(
            legacy, timerfd, "--scenario", "ms:1:20",
            "--require-cpu-quota-capacity",
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("requires --require-unrestricted-cpus N", result.stderr)

    @unittest.skipUnless(hasattr(os, "sched_getaffinity"),
                         "Linux CPU affinity API required")
    def test_unrestricted_affinity_contract(self):
        allowed = len(os.sched_getaffinity(0))
        if not 1 <= allowed <= 4:
            self.skipTest("affinity contract accepts 1..4 allowed CPUs")
        legacy = self.fake_binary("legacy", 110, 130)
        timerfd = self.fake_binary("timerfd", 70, 80)
        result = self.collect(legacy, timerfd, "--scenario", "ms:1:20",
                              "--require-unrestricted-cpus", str(allowed))
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads((self.root / "out" / "summary.json").read_text())
        self.assertEqual(report["metadata"]["unrestricted_cpu_count_required"], allowed)
        self.assertEqual(len(report["metadata"]["benchmark_affinity_cpus"]), allowed)


class FourCpuEvidenceAuditTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.sha = "0123456789abcdef0123456789abcdef01234567"
        self.idle = self.make_condition("idle", duty=0)
        self.loaded = self.make_condition("loaded25", duty=25)

    def make_condition(self, name, duty):
        from timer_baseline import DEFAULT_SCENARIOS
        from review_timerfd_fourcpu import SCENARIOS
        root = self.root / name
        root.mkdir()
        metadata = {
            "git_sha": self.sha,
            "benchmark_affinity_mode": "inherited_full_allowed",
            "unrestricted_cpu_count_required": 4,
            "cpu_quota_capacity_required": True,
            "cpu_cgroup_max": "400000 100000",
            "cpu_quota_capacity_cores": 4,
            "cpu_affinity_allowed": [0, 1, 2, 3],
            "benchmark_affinity_cpus": [0, 1, 2, 3],
            "duration_ms": 1500,
            "trials_per_case_per_backend": 20,
            "scenarios": SCENARIOS,
            "background_load": {
                "duty_percent_of_one_core": duty,
                "cpu": 0 if duty else None,
            },
        }
        self.assertEqual(len(DEFAULT_SCENARIOS), 5)
        rows = []
        summaries = {}
        for scenario in SCENARIOS:
            mode, count, period = scenario.split(":")
            summary = {}
            for backend in ("legacy", "timerfd"):
                p99 = 120 if backend == "legacy" else 80
                lag = 140 if backend == "legacy" else 90
                for trial in range(1, 21):
                    position = (1 if backend == "legacy" else 2) if trial % 2 else (
                        2 if backend == "legacy" else 1)
                    rows.append({
                        "scenario": scenario, "trial": trial, "backend": backend,
                        "position": position, "mode": mode, "timers": count,
                        "period": period, "duration_ms": 1500, "p99_us": p99,
                        "deadline_lag_p99_us": lag if mode == "ms" else "",
                    })
                summary[backend] = {"p99_us": {"median": p99, "max": p99}}
                if mode == "ms":
                    summary[backend]["deadline_lag_p99_us"] = {
                        "median": lag, "max": lag}
            summary["paired_p99"] = {
                "timerfd_better_runs": 20, "total_pairs": 20}
            if mode == "ms":
                summary["paired_deadline_lag_p99"] = {
                    "timerfd_better_runs": 20, "total_pairs": 20}
            summaries[scenario] = summary
        (root / "summary.json").write_text(
            json.dumps({"metadata": metadata, "summaries": summaries}))
        with (root / "paired_samples.csv").open("w", newline="") as fh:
            writer = csv.DictWriter(fh, fieldnames=list(rows[0]))
            writer.writeheader()
            writer.writerows(rows)
        return root

    def rewrite_report(self, path, mutate):
        document = json.loads(path.read_text())
        mutate(document)
        path.write_text(json.dumps(document))

    def rewrite_rows(self, path, mutate):
        with path.open(newline="") as fh:
            rows = list(csv.DictReader(fh))
        mutate(rows)
        with path.open("w", newline="") as fh:
            writer = csv.DictWriter(fh, fieldnames=list(rows[0]))
            writer.writeheader()
            writer.writerows(rows)

    def test_valid_evidence_is_not_production_approval(self):
        result = audit_pair(self.idle, self.loaded, self.sha)
        self.assertEqual(result["evidence_integrity"], "PASS")
        self.assertEqual(result["total_independent_runs"], 400)
        self.assertEqual(result["production_migration"], "NO-GO")
        self.assertEqual(result["idle"]["scenarios"]["ms:64:20"]
                         ["paired_deadline_lag_p99"]["timerfd_better_runs"], 20)

    def test_wrong_sha_is_rejected(self):
        self.rewrite_report(self.loaded / "summary.json",
                            lambda d: d["metadata"].update(git_sha="wrong"))
        with self.assertRaisesRegex(ValueError, "git_sha"):
            audit_pair(self.idle, self.loaded, self.sha)

    def test_incomplete_raw_trials_are_rejected(self):
        self.rewrite_rows(self.idle / "paired_samples.csv",
                          lambda rows: rows.pop())
        with self.assertRaisesRegex(ValueError, "wrong raw row count"):
            audit_pair(self.idle, self.loaded, self.sha)

    def test_duplicate_pair_even_with_right_count_is_rejected(self):
        def replace_pair(rows):
            rows[1] = dict(rows[0])
        self.rewrite_rows(self.idle / "paired_samples.csv", replace_pair)
        with self.assertRaisesRegex(ValueError, "duplicate"):
            audit_pair(self.idle, self.loaded, self.sha)

    def test_order_reversal_is_rejected(self):
        self.rewrite_rows(self.loaded / "paired_samples.csv",
                          lambda rows: rows[0].update(position="2"))
        with self.assertRaisesRegex(ValueError, "alternation"):
            audit_pair(self.idle, self.loaded, self.sha)

    def test_missing_deadline_sample_is_rejected(self):
        self.rewrite_rows(self.loaded / "paired_samples.csv",
                          lambda rows: rows[0].update(deadline_lag_p99_us=""))
        with self.assertRaisesRegex(ValueError, "missing/non-numeric"):
            audit_pair(self.idle, self.loaded, self.sha)

    def test_inadequate_quota_is_rejected(self):
        self.rewrite_report(self.idle / "summary.json",
                            lambda d: d["metadata"].update(cpu_cgroup_max="300000 100000"))
        with self.assertRaisesRegex(ValueError, "only 3.000 cores"):
            audit_pair(self.idle, self.loaded, self.sha)

    def test_summary_does_not_override_raw_samples(self):
        self.rewrite_report(
            self.idle / "summary.json",
            lambda d: d["summaries"]["ms:64:20"]["timerfd"]["p99_us"].update(max=1))
        with self.assertRaisesRegex(ValueError, "summary=1 raw=80"):
            audit_pair(self.idle, self.loaded, self.sha)

    def test_mismatched_idle_loaded_cpu_metadata_is_rejected(self):
        self.rewrite_report(self.loaded / "summary.json", lambda d: d["metadata"].update(
            cpu_affinity_allowed=[4, 5, 6, 7],
            benchmark_affinity_cpus=[4, 5, 6, 7],
            background_load={"duty_percent_of_one_core": 25, "cpu": 4}))
        with self.assertRaisesRegex(ValueError, "affinity mismatch"):
            audit_pair(self.idle, self.loaded, self.sha)


if __name__ == "__main__":
    unittest.main()
