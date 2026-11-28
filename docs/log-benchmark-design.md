# Log benchmark calibration

The original `perf_ent_log` reported submission-only rates, with different
work sizes and a reused handle. Version 2 measures the whole ordinary log
workload. It is observational, not a cross-machine performance promise.

## Workload and accounting

- The default smoke invocation still runs without arguments. The explicit
  form is `perf_ent_log sync|buffered producers body_bytes total_records queue_limit_bytes [--require-all]`.
- The comparison matrix has eight cells: synchronous/buffered, 1/4 producers,
  and 64/2,048 **body** bytes including the final LF. The INFO/time/thread
  prefix is additional. Every cell uses equal total attempts, divided
  evenly among producers, with a fixed ASCII body and unique worker/sequence.
- Each process creates an exclusive temporary directory and new handle.
  Debug mirroring and retention are disabled; batch=256, interval=0, queue
  limit=64 MiB for the standard lossless comparison. No warm-up records,
  cache eviction, real application logs or external services are used.
- All producers are ready at a common gate before measurement starts.
  There are no allocations for samples, sorting, or file reading in
  the measured window. The buffer worker's CPU is included.
- Only ENT_SYS_NORMAL denotes acceptance; ENT_LOG_QUEUE_FULL is rejection.
  Every other status invalidates the trial. After successful handle and
  service closure, all generated daily files are read in binary mode,
  normalizing Windows CRLF. The marker, INFO/thread fields, exact body,
  identity and one occurrence of every accepted record are verified;
  rejected records must be absent. Readback verifies stdio-visible
  records, not physical-disk durability. Invalid measurements/readback
  retain the generated files and report the failure. Healthy trials
  clean their own directories after verification.

## Common measurement windows

| Metric | Boundaries / definition |
|---|---|
| submit_ns | ready-gate release through all producer joins |
| stats_ns | subsequent single buffer-stat query up to handle close entry |
| handle_close_ns | handle close entry to return; includes worker drain and cleanup |
| service_close_ns | handle close return through service close completion/endpoint |
| close_ns | handle_close_ns + service_close_ns |
| drain_ns | stats_ns + close_ns (all post-submit work, not pure I/O drain) |
| full_ns / full_cpu_ns | common start to completion of service close |
| written_per_sec | verified written / full wall seconds |
| cpu_ns_per_written | full process CPU / verified written |
| accepted_latency_p99_ns | nearest-rank P99 of calls returning NORMAL |
| latency_p99_ns | nearest-rank P99 of all calls, including any rejections |

POSIX uses monotonic wall and process CPU time (getrusage fallback);
Windows uses QPC initialized on the main thread and GetProcessTimes
(kernel + user). Per-call timings bracket ENT_LogPrint only. Process CPU
includes active producer/worker threads, not just the producer main
thread. The queue snapshot can include records already removed from the
linked queue and being written. It measures bytes, not pending record
counts. All integer phase identities and counts are checked by the
collector. Zero acceptance gives -1 for per-written CPU/accepted P99
(undefined, never a favorable efficiency observation).

## Reproduction

Build the existing CMake `perf_ent_log` target (Release, fixed compiler and
feature configuration). Use one local filesystem and the same affinity
for every compared process. For example:

```sh
perf_ent_log buffered 4 2048 20000 67108864
python3 scripts/log_baseline.py --binary BUILD/bin/perf_ent_log \
  --revision REVISION --output-dir NEW_OUTPUT --temp-root EXISTING_LOCAL_ROOT \
  --trials 20 --records 20000
```

For a paired comparison pass `--candidate OTHER_BINARY --candidate-revision
OTHER_REVISION`. Odd pairs run base first and even pairs candidate first.
Pass a JSON build description with `--build-info`. The collector retains
original metrics and raw process output, CPU/OS/filesystem metadata,
binary hashes, configuration, and a fixed scenario order in CSV/JSON.
Any invalid observation ends the matrix with an explicit incomplete
result, never silently excludes and replaces it. A primary lossless
matrix passes --require-all through to the benchmark and admits only
exactly all accepted/written, zero rejection/error. Unexpected queue
rejection retains the synthetic files and verified counts.
`--allow-rejections` is for separate bounded-queue studies, not the
lossless performance matrix.

The CTest self-tests cover partial launch with actual joined/verified
producer records and recovery, all eight small lossless cells, bounded
full-queue rejection and a missing-record readback fixture. The Python
unit checks cover counter, time, percentile-population and rate identities.

## Candidate admission plan (before candidate measurements)

The calibration runs use the same calibrated binary as both A and A
in ten alternating pairs per cell (20 baseline observations per cell).
This describes measurement repeatability rather than a speedup.
The primary close-backlog cell is buffered / 4 producers / 2048 B,
selected from the workload/design and pre-candidate smoke showing
substantial accepted backlog. Use 20,000 attempts, 64 MiB budget, same
host and affinity, and unchanged calibrated collector for any subsequent
candidate. Before production selection, run 20 alternating A/B pairs
per cell; retain every result.

For a private change that preserves batching of accepted records during
owner close, require a meaningful close improvement in the primary cell:
median paired close time ratio B/A <=0.80, at least 15/20 close times
lower, median full verified throughput ratio >=1.05, and median full
CPU per written ratio <=1.00. For every cell, require median full
throughput ratio >=0.95, median full CPU/written ratio <=1.05, median
accepted call P99 ratio <=1.10, nearest-rank P90 of the 20 paired accepted
call P99 ratios <=1.25, and for buffered cells median close ratio <=1.10.
All cells must have 20 complete, lossless pairs and 20 defined ratios
for every gated metric (zero denominators are inconclusive). Report extrema and all
raw results; the P90 of run ratios is not a pooled per-call P99.
Baseline repeatability is assessed first; if it cannot distinguish
the proposed effect, or any candidate gate fails, retain the original
runtime rather than seeking a favorable run. These are new log-specific
criteria, not a revision of timer acceptance.

Additionally require an independent code/data review, preservation of
INFO batching, ERROR/FATAL and stderr forced flush, explicit buffer
disable, rollover/last partial batch, owner close/retry/error semantics,
same public ABI, local relevant regression/sanitizers and all existing
required platform CI. Any implementation must be a separate focused
commit; the benchmark can be delivered independently if optimization
is not admitted.
