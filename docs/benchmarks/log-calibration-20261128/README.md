# Log benchmark calibration — 2026-11-28

**Result: calibrated measurement and evidence are complete. No production
optimization is admitted in this batch.** The same-code comparisons expose
host/workload variation; they are not A/B speedups. The existing logger
runtime and all previous timer acceptance criteria remain unchanged.

Source: public baseline `251e2ee0776f4df966005e5eb1f5bd9880b48b66`;
frozen benchmark commit `33239b8d74d9921251d8bb960faa92f66d12e157`.
The measured binary SHA-256 is
`31944dba95206077014b5f9b97f8af25e61279032b2409ff0f579c06b1d2be77`
in **both** roles and both natural workload matrices.

## Host and protocol

Linux x86_64, Debian 13, GCC 14.2.0, CMake 3.31.10, Release,
all optional DB/Lua backends OFF. Fixed CPU affinity 0,1,2,3 (quota
four CPUs, host allowed CPUs 0–4). The synthetic output root is on tmpfs,
not a durable-disk benchmark. Every trial is a fresh process, handle
and directory. No cache eviction, service connection or application data.
See the actual [build metadata](build-info.json) and
[20k metadata](aa/metadata.json), [100k metadata](aa-extended/metadata.json)
for kernel/CPU/memory/configuration/hash details.
[Measurement/acceptance design](../../log-benchmark-design.md) was
committed before collection and before any production candidate.

## Real observations

| Matrix | Trials | Records accepted/written | Rejected/errors | Invalid |
|---|---:|---:|---:|---:|
| 20,000 records, 64 MiB queue | 160 | 3,200,000 | 0 / 0 | 0 |
| 100,000 records, 256 MiB queue | 160 | 16,000,000 | 0 / 0 | 0 |

Each of the eight cells has 10 alternating pairs (20 observations).
Every record body and unique worker/sequence identity was checked
after handle and service closure. Cumulative body bytes were
20,275,200,000. These are actual readback-visible records, not a claim
about fsync or physical persistence.

Per-scenario baseline summaries combine both identical-binary roles
(20 runs per cell). All timings are the defined full/submit/close
windows; no cross-host throughput comparison.

### 20,000-record baseline

| Scenario | Submit accepted/s median | Full written/s median | Full CPU ns/written median | Accepted call P99 median (µs) | Post-submit median (ms) | Total close median (ms) | Queue snapshot median (MiB) |
|---|---:|---:|---:|---:|---:|---:|---:|
| sync:1:64 | 800,380 | 799,642 | 1165.8 | 8.108 | 0.026 | 0.023 | 0.000 |
| sync:1:2048 | 424,442 | 424,183 | 2317.9 | 4.073 | 0.031 | 0.027 | 0.000 |
| sync:4:64 | 472,394 | 472,137 | 2829.8 | 59.369 | 0.025 | 0.023 | 0.000 |
| sync:4:2048 | 250,829 | 250,709 | 4963.0 | 100.776 | 0.027 | 0.025 | 0.000 |
| buffered:1:64 | 610,950 | 607,231 | 2297.6 | 8.325 | 0.115 | 0.113 | 0.000 |
| buffered:1:2048 | 392,505 | 350,063 | 4080.0 | 17.273 | 6.392 | 6.389 | 8.662 |
| buffered:4:64 | 886,622 | 851,869 | 2940.9 | 50.229 | 0.263 | 0.261 | 0.000 |
| buffered:4:2048 | 540,233 | 419,972 | 4863.7 | 45.156 | 9.796 | 9.794 | 13.394 |

### 100,000-record extended baseline

| Scenario | Submit accepted/s median | Full written/s median | Full CPU ns/written median | Accepted call P99 median (µs) | Post-submit median (ms) | Total close median (ms) | Queue snapshot median (MiB) |
|---|---:|---:|---:|---:|---:|---:|---:|
| sync:1:64 | 907,215 | 906,977 | 1092.0 | 2.043 | 0.030 | 0.028 | 0.000 |
| sync:1:2048 | 425,344 | 425,270 | 2315.4 | 4.085 | 0.041 | 0.037 | 0.000 |
| sync:4:64 | 414,407 | 414,340 | 4285.3 | 75.966 | 0.032 | 0.031 | 0.000 |
| sync:4:2048 | 206,213 | 206,198 | 8029.6 | 146.194 | 0.032 | 0.030 | 0.000 |
| buffered:1:64 | 614,539 | 613,935 | 2290.1 | 8.229 | 0.172 | 0.168 | 0.000 |
| buffered:1:2048 | 413,828 | 376,438 | 4036.4 | 15.719 | 12.126 | 12.123 | 17.072 |
| buffered:4:64 | 771,879 | 770,257 | 3221.2 | 64.409 | 0.253 | 0.251 | 0.000 |
| buffered:4:2048 | 638,351 | 360,714 | 5822.4 | 33.604 | 116.396 | 116.393 | 116.320 |

## Repeatability: identical-code paired ratios

B/A is the second named role versus the baseline role, with
alternating execution order. It is not an optimization ratio.

### 20k A/A

| Scenario | Full throughput median B/A | CPU/written median | Call-P99 median | Call-P99 ratio P90 | Close median |
|---|---:|---:|---:|---:|---:|
| sync:1:64 | 0.923 | 1.154 | 1.059 | 7.574 | 1.049 |
| sync:1:2048 | 1.232 | 0.824 | 0.899 | 1.034 | 0.975 |
| sync:4:64 | 0.988 | 1.066 | 0.978 | 1.450 | 0.903 |
| sync:4:2048 | 0.968 | 0.994 | 1.240 | 1.787 | 0.947 |
| buffered:1:64 | 1.008 | 0.985 | 0.985 | 1.010 | 1.053 |
| buffered:1:2048 | 1.141 | 0.926 | 0.582 | 1.664 | 0.414 |
| buffered:4:64 | 1.041 | 0.972 | 0.931 | 1.154 | 1.176 |
| buffered:4:2048 | 1.080 | 0.942 | 0.985 | 1.778 | 0.663 |

The primary natural backlog cell buffered:4:2048 already appeared
to have a 0.663 median close ratio **with the exact same binary**.
Only 6/10 pairs favored that label; close ratios ranged from 0.138 to
6.179. The queue snapshot spanned 3.33–31.49 MiB and correlated
strongly with close time (Spearman rho=0.952). Sync:1:64 call P99
had two groups of 10 observations, 1.773–2.192 us and 14.025–15.830 us.
This makes a short-run effect claim unreliable.

A single [predeclared longer-workload extension](aa-extended-plan.md)
was performed, not a retry of the 20k matrix.

### 100k A/A

| Scenario | Full throughput median B/A | CPU/written median | Call-P99 median | Call-P99 ratio P90 | Close median |
|---|---:|---:|---:|---:|---:|
| sync:1:64 | 1.059 | 0.953 | 0.935 | 1.770 | 0.914 |
| sync:1:2048 | 0.983 | 1.015 | 0.996 | 1.098 | 1.089 |
| sync:4:64 | 1.046 | 0.870 | 1.006 | 1.083 | 0.922 |
| sync:4:2048 | 1.038 | 0.894 | 0.915 | 1.177 | 0.978 |
| buffered:1:64 | 0.958 | 1.010 | 0.960 | 1.143 | 1.092 |
| buffered:1:2048 | 1.050 | 1.000 | 1.046 | 1.598 | 0.277 |
| buffered:4:64 | 0.973 | 1.014 | 1.306 | 1.453 | 0.872 |
| buffered:4:2048 | 1.030 | 0.983 | 1.093 | 1.408 | 0.919 |

The longer workload improves repeatability in several cells, but
buffered:4:64's same-code call-P99 median ratio is 1.306; the primary
buffered:4:2048 P90 of P99 ratios is 1.408, beyond the proposed 1.25
guardrail. The buffered:1:2048 close median ratio of 0.277 also
illustrates variable natural backlog. No further repeatability retry
or production candidate was started. These observations limit the
ability to distinguish the proposed effect, not the correctness of
the measurement windows or record verification.

Raw [20k CSV](aa/samples.csv), [20k output](aa/observations.jsonl),
[20k summary](aa/summary.json); [100k CSV](aa-extended/samples.csv),
[100k output](aa-extended/observations.jsonl),
[100k summary](aa-extended/summary.json). No formal samples were dropped.

## Equal-backlog baseline mechanism diagnostic

A separate Linux-only diagnostic linked the unmodified baseline logger
objects with a wrapper counting **explicit** file fflush calls. See the
[fixed plan](flush-diagnostic-plan.md), [diagnostic source](flush_diagnostic.c),
[build command](flush-diagnostic-build.json), [collector](collect-flush-diagnostic.py),
[raw CSV](flush-diagnostic/samples.csv) and [raw output](flush-diagnostic/observations.jsonl).

| Existing baseline path | Fixed accepted/written per run | Charged backlog bytes | Explicit fflush per run (5 runs) | Release-through-close median (ms) |
|---|---:|---:|---:|---:|
| Owner already closing at release | 4,097 / 4,097 | 4,359,208 | 4,097 (every run) | 3.643 |
| Release while normally buffered, then close | 4,097 / 4,097 | 4,359,208 | 16 (every run) | 1.641 |

All ten processes verified every record, including the last partial
batch. The wrapper counts explicit library calls, not implicit libc
writes or fclose. The two paths have different synchronization and
owner-close scheduling, and the active path polls queue state. Their
wall/CPU values (including all observed variation) are diagnostic only,
not production A/B evidence.

Independent source review identified a minimal future candidate:
retain the handle's existing buffering configuration until accepted
records have drained and the worker has joined, while keeping the
existing CLOSING admission state and fast flag, forced ERROR/FATAL and
stderr flush, explicit user buffer-disable behavior, rollover,
fclose/error handling and owner retry contracts. This is **not
implemented** in the present batch. Long-record formatting allocations
remain a separate subsequent task.

## Independent review

Astra Max independently checked the calibrated C/Python sources, gate
and close ordering, failed-trial retention, rate and percentile
definitions, then compared every original process observation with
the CSV and recomputed the paired statistics in both matrices. The
extended matrix still has four forward P99-ratio P90 values above 1.25
(seven cells exceed it in at least one label direction). The five
fixed-backlog pairs, their byte/record counts and explicit flush
counts were also independently verified. No production candidate is
supported by the natural-workload admission evidence.

## Local verification and remaining gates

- Release full no-DB/Lua build succeeded.
- Five focused CTests passed: ordinary log and flush deadline, the
  preserved partial-launch test, accounting/readback test, and collector
  unit checks (nine tests). ASan/UBSan and TSan each passed four
  focused CTests. [Logs](local-validation/).
- A normal mixed-overload smoke accepted/wrote 8,533 of 20,000,
  rejected 11,467; the strict lossless fixture rejected all 400 and
  stopped with a recorded invalid observation and retained exclusive
  directory as intended. These are separate expected functional
  cases, not excluded natural-matrix samples. They ran on the final
  pre-commit source before the frozen commit; see [fixtures](functional-fixtures/).
- No shipping source, public header, message-code, lifecycle behavior
  or ABI changed. Scope is only the public log benchmark, tests and
  evidence. Native Windows and ARM64 and standard remote gates remain
  to be completed by PR CI; see [initial CI triage](ci-triage.md); local DB/Lua and external services were not used.

Reproduce using the recorded build options, a separate temp root, and
`scripts/log_baseline.py` as in [the design](../../log-benchmark-design.md).
For A/A, supply the same binary in both --binary and --candidate and
the same revision. Use --trials 10, default --records 20000 and
64 MiB; the extension uses --records 100000 --queue-limit-bytes 268435456.
Never interpret identical-code ratios as production speedup.

### Executed local checks (command form)

```sh
cmake -S SOURCE -B RELEASE -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON   -DENT_ENABLE_SQLITE=OFF -DENT_ENABLE_MYSQL=OFF   -DENT_ENABLE_PGSQL=OFF -DENT_ENABLE_LUA=OFF
cmake --build RELEASE -j3
ctest --test-dir RELEASE --output-on-failure -R '^(test_perf_ent_log_partial_start|test_perf_ent_log_accounting|test_log_baseline_collector|test_ent_log|test_ent_log_flush_deadline)$'
python3 scripts/test_log_baseline.py
taskset -c 0,1,2,3 python3 scripts/log_baseline.py --binary FROZEN --candidate FROZEN   --revision 33239b8d74d9921251d8bb960faa92f66d12e157   --candidate-revision 33239b8d74d9921251d8bb960faa92f66d12e157   --output-dir NEW_OUTPUT --temp-root LOCAL_ROOT --build-info BUILD_JSON --trials 10
```

The sanitizer builds used Debug, the same backend settings,
`-fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -g` or
`-fsanitize=thread -fno-omit-frame-pointer -fno-pie -g`, and
`-fsanitize=... -no-pie` executable linker flags. Relevant log tests,
partial launch and accounting were run in each build. The fixed-backlog
diagnostic reused the actual calibrated log objects; its compile/link
arguments are preserved in the JSON file. The separate process
collector has a bounded timeout.
