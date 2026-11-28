#!/usr/bin/env python3
"""Unit checks for ordinary log measurement identities."""
import unittest

from log_baseline import parse_result, validate_result, rates, stats_rows


def fixture():
    m = {
        "measurement_version": 2, "mode": "buffered", "producers": 4,
        "body_bytes": 64, "attempts": 400, "accepted": 400, "rejected": 0,
        "errors": 0, "written": 400, "verified": 1, "files": 1,
        "queue_limit_bytes": 67108864, "queued_after_submit_bytes": 1024,
        "rejected_counter": 0, "flush_batch": 256, "flush_interval_ms": 0,
        "submit_ns": 1000000, "submit_cpu_ns": 2500000, "stats_ns": 5000,
        "handle_close_ns": 90000, "service_close_ns": 5000, "close_ns": 95000,
        "drain_ns": 100000, "full_ns": 1100000, "full_cpu_ns": 2600000,
        "latency_samples": 400, "latency_p50_ns": 500,
        "latency_p95_ns": 1000, "latency_p99_ns": 3000,
        "latency_max_ns": 20000, "accepted_latency_samples": 400,
        "accepted_latency_p99_ns": 3000, "body_bytes_written": 25600,
    }
    m.update(rates(m))
    return m


def line(m):
    return "log_measure " + " ".join(
        f"{k}={v:.3f}" if isinstance(v, float) else f"{k}={v}"
        for k, v in m.items())


class LogBaselineTests(unittest.TestCase):
    case = ("buffered", 4, 64)
    limit = 67108864

    def test_valid(self):
        m = parse_result("service initialized\n" + line(fixture()) + "\n")
        validate_result(m, self.case, 400, self.limit)

    def test_duplicate_metric(self):
        with self.assertRaises(ValueError):
            parse_result(line(fixture()) + " written=400")

    def test_missing_metric(self):
        m = fixture()
        del m["close_ns"]
        with self.assertRaises(ValueError):
            parse_result(line(m))

    def test_nonfinite(self):
        m = fixture()
        m["written_per_sec"] = float("nan")
        with self.assertRaises(ValueError):
            parse_result(line(m))

    def test_inconsistent_measurements(self):
        for key, value in (("written", 399), ("full_ns", 1099999),
                           ("close_ns", 0), ("submit_cpu_ns", 3000000),
                           ("rejected_counter", 1), ("latency_samples", 399),
                           ("latency_p99_ns", 999), ("accepted_latency_p99_ns", 2999),
                           ("written_per_sec", 1.0), ("measurement_version", 1)):
            with self.subTest(key=key):
                m = fixture()
                m[key] = value
                with self.assertRaises(ValueError):
                    validate_result(parse_result(line(m)), self.case, 400, self.limit)

    def test_all_rejected(self):
        m = fixture()
        m.update(queue_limit_bytes=1, accepted=0, rejected=400, written=0,
                 files=0, queued_after_submit_bytes=0, rejected_counter=400,
                 accepted_latency_samples=0, accepted_latency_p99_ns=-1,
                 body_bytes_written=0)
        m.update(rates(m))
        parsed = parse_result(line(m))
        validate_result(parsed, self.case, 400, 1, require_all=False)
        with self.assertRaises(ValueError):
            validate_result(parsed, self.case, 400, 1)

    def test_mixed_latency_populations(self):
        m = fixture()
        m.update(accepted=200, rejected=200, written=200,
                 rejected_counter=200, accepted_latency_samples=200,
                 accepted_latency_p99_ns=5000, body_bytes_written=12800)
        m.update(rates(m))
        validate_result(parse_result(line(m)), self.case, 400, self.limit,
                        require_all=False)

    def test_paired_ratios(self):
        base = fixture()
        candidate = fixture()
        candidate.update(handle_close_ns=40000, close_ns=45000, drain_ns=50000,
                         full_ns=1050000, full_cpu_ns=2400000)
        candidate.update(rates(candidate))
        rows = []
        for trial in (1, 2):
            for variant, m in (("base", base), ("candidate", candidate)):
                rows.append(dict(m, scenario="buffered:4:64", trial=trial,
                                 variant=variant, status="ok"))
        s = stats_rows(rows, True)["paired_ratios"][0]
        self.assertEqual(s["pairs"], 2)
        self.assertAlmostEqual(s["written_per_sec"]["median"], 1100000/1050000)
        self.assertEqual(s["written_per_sec"]["above_one"], 2)
        self.assertEqual(s["close_ns"]["below_one"], 2)

    def test_invalid_row_never_becomes_success(self):
        rows = [dict(fixture(), scenario="buffered:4:64", trial=1,
                     variant="base", status="ok"),
                dict(scenario="buffered:4:64", trial=1, variant="candidate",
                     status="invalid", invalid_reason="record accounting failed")]
        self.assertEqual(stats_rows(rows, True)["paired_ratios"], [])


if __name__ == "__main__":
    unittest.main()
