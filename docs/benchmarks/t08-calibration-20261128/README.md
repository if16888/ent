# T08 timer measurement calibration — 2026-11-28

## Decision

The calibration changes only benchmark measurement, collection, tests and documentation. The production timer code, public headers and ABI are unchanged from the reviewed baseline. The corrected polling baseline supports a separate experiment with an absolute-deadline, stop-notified wait. Production adoption remains gated by the [T08 design](../../timer-rt-worker-wakeup-design.md#acceptance-gates-pre-registered-review-before-implementation).

## Environment and method

- Base commit `3405777718fe22469404391b6765ee9a1f75a593`. Candidate benchmark C source SHA-256 `a2af6d61045c47338d6f17e05fc2e0a0aec1abd07876fd8fda528f88069c9018`. Executable and earlier source hashes are in [metadata.json](metadata.json).
- Debian GNU/Linux 13 (trixie), kernel 6.18.57, x86_64, INTEL(R) XEON(R) PLATINUM 8573C. Benchmark affinity CPUs 0, 1, cgroup capacity four logical cores, container memory limit 16 GiB, tmpfs build and result paths.
- cc (Debian 14.2.0-19) 14.2.0, flags `-O3 -DNDEBUG -std=gnu99 -Wall -Wextra -DENT_TIMER_TEST_HOOKS=1 -pthread -lrt`. Both executables compiled with the same unchanged runtime sources and generated message declarations. Local full build used CMake 3.31.10 Release with SQLite/MySQL/PostgreSQL/Lua disabled.
- Nine scenarios, 3 complete pairs per scenario, a 4000 ms requested steady observation per process. Order alternates AB, BA, AB. Each launch is a fresh process, with neither warm-up nor added synthetic background load. Host scheduling and caches are uncontrolled.
- All 54 final observations were accepted. An initial format-review run was interrupted after 7 completed observations, with one further invocation in progress. Those completed rows and their separate executable hashes are archived as a distinct experiment.

## Paired resource observations

All numbers are medians of three observations per benchmark version. CPU percentages refer to one logical core. The switch totals are process-wide voluntary context switches. The old counter endpoint includes postprocessing. The new steady rate uses the steady window and the actual wall-clock denominator.

| Timers × period | Full CPU old/new (%) | Full switches old/new | New steady CPU (%) | New steady switches/timer/s | New received callbacks |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1 × 1 ms | 3.32/3.25 | 7,858/7,851 | 3.24 | 1,962.19 | 3,907 |
| 1 × 20 ms | 1.49/1.67 | 3,918/3,885 | 1.66 | 970.49 | 199 |
| 1 × 1,000 ms | 1.36/1.45 | 3,623/3,609 | 1.44 | 901.71 | 4 |
| 16 × 1 ms | 17.17/17.59 | 124,470/123,169 | 17.49 | 1,921.85 | 61,321 |
| 16 × 20 ms | 9.19/8.48 | 62,088/62,507 | 8.36 | 974.51 | 3,200 |
| 16 × 1,000 ms | 4.19/4.36 | 59,406/59,389 | 4.26 | 925.86 | 64 |
| 64 × 1 ms | 51.26/50.02 | 512,995/513,645 | 49.86 | 1,990.74 | 256,624 |
| 64 × 20 ms | 19.70/19.56 | 256,707/256,758 | 19.41 | 997.05 | 12,833 |
| 64 × 1,000 ms | 10.56/10.24 | 238,379/238,020 | 10.07 | 923.52 | 256 |

The corrected 64×1000 ms steady window uses 10.07% of a core and 923.52 voluntary switches per timer-second. The 64×20 ms steady window uses 19.41% and 997.05 switches per timer-second. The 1 ms workloads remain more active. All 27 final version-2 observations had zero truncated callbacks, two additional threads per timer and zero added FDs. Thread and FD counts returned to their original values after Close. The observed old/new CPU and switch differences include scheduler variation and the changed observation boundary. No runtime performance improvement was tested.

## Tail observations

All listed times are in microseconds. Interval P99 is the nearest-rank percentile of a trial’s recorded absolute inter-arrival errors across its timers. The table reports the median of those three trial-level values. Delete worst is the maximum of the three trial Delete P99 values. Individual Delete operation P99 pools the raw nanosecond values from the three new trials. An asterisk marks an operation P99 based on fewer than 100 samples.

| Timers × period | New minimum intervals/trial | New P99-eligible trials | Interval P99 median old/new (µs) | Delete P99 worst old/new (µs) | New individual Delete P99 (µs; N) |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1 × 1 ms | 3890 | 3/3 | 1,601.378/1,813.297 | 648.624/322.814 | 322.814 (3 ops) * |
| 1 × 20 ms | 198 | 3/3 | 2,448.394/2,229.079 | 1,058.335/1,104.020 | 1,104.020 (3 ops) * |
| 1 × 1,000 ms | 2 | 0/3 | 263.892/341.005 | 1,081.258/1,128.156 | 1,128.156 (3 ops) * |
| 16 × 1 ms | 60507 | 3/3 | 1,898.893/1,883.758 | 2,674.553/2,854.718 | 2,854.718 (48 ops) * |
| 16 × 20 ms | 3184 | 3/3 | 2,564.320/1,923.059 | 3,353.133/2,512.517 | 2,512.517 (48 ops) * |
| 16 × 1,000 ms | 48 | 0/3 | 307.617/79.417 | 4,405.654/1,199.028 | 1,199.028 (48 ops) * |
| 64 × 1 ms | 251810 | 3/3 | 391.921/319.737 | 1,994.993/5,855.279 | 2,056.251 (192 ops) |
| 64 × 20 ms | 12763 | 3/3 | 1,207.164/1,104.833 | 3,072.965/1,764.184 | 1,302.070 (192 ops) |
| 64 × 1,000 ms | 192 | 3/3 | 836.013/807.353 | 1,946.013/1,198.140 | 1,184.063 (192 ops) |

A four-second observation of one or 16 timers at a one-second period yields too few intervals per trial for the timing-tail gate. Two separate strict collections supplied the required sample count.

| Timers × period | Requested observation | Received callbacks | Intervals | Minimum intervals/timer | Trial P99 (µs) |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1 × 1000 ms | 105 s | 105 | 104 | 104 | 327.681 |
| 16 × 1000 ms | 10 s | 160 | 144 | 9 | 1148.497 |

Each long observation was a single functional sample. These meet the count floor and demonstrate that the separate tail collection works. They do not replace the future same-host 20-trial candidate comparison. The short one-timer resource trial stays in the resource archive.

## Local validation and intentionally rejected observations

- Release no-DB CMake build and complete CTest suite: 36/36 passed.
- Collector tests (existing CI discovery entry point): 31/31 passed, including old/new format compatibility, measurement window arithmetic, sample floors, per-timer counts, individual Delete quantiles, incomplete-run records and concurrent output-directory ownership.
- Real old-reader/new-producer, new-reader/old-producer, current baseline and experimental paired timerfd smokes passed. The real version-2 T08 profile also ran all 9 cells successfully.
- Focused ASan/UBSan millisecond and microsecond normal-workload smokes and TSan microsecond smoke passed. GCC warning-enabled direct benchmark builds emitted no diagnostics. The public scope check and whitespace check passed.
- An intentionally too-short 1500 ms observation with two 1000 ms timers captured one callback and zero intervals on each timer. It was rejected and no summary was written.
- An intentionally oversized observation of one 1 ms timer for 11 s received 10,975 callbacks, stored 8,192, and recorded 2,783 truncated callbacks. The run was rejected and no summary was written.

The two rejected observations are recorded with their original diagnostic output and are excluded from valid observations.

## Raw data

- [observations.csv](observations.csv) contains all 74 recorded trial rows, identified by experiment and benchmark version. The final comparison uses only the 54 `paired-4s` rows. The standalone resource and tail, interrupted preliminary, and expected-invalid rows are retained separately by experiment.
- [timer_samples.csv](timer_samples.csv) contains the 992 validated per-timer rows, including Delete times in nanoseconds.
- [metadata.json](metadata.json) records each experiment’s provenance and settings. Unnecessary machine hostnames and absolute temporary paths have been omitted from the published copy.
- [invalid-trials.txt](invalid-trials.txt) contains the two rejected observations’ original diagnostic output.

## Next implementation gate

Independent design review verified all 27 paired observations per version,
the 729 final per-timer records, sample coverage and the observed resource
counts. It recommends proceeding with a focused Linux RT wait experiment.

- Reuse the independent monotonic `workerCv` and the existing callback mutex.
  An internal wait helper must operate on the actual native mutex in
  `utl_thread.c` and stay outside the dynamic public symbol list.
- Keep one absolute deadline through early notifications, recheck the stop
  predicate under the associated mutex, and preserve periodic coalescing,
  callback isolation, self-delete and external shutdown order.
- Preserve polling when only worker CV initialization fails. Include the CV
  in partial initialization cleanup before releasing its mutex.
- Validate the wait-before-stop, stop-during-wait, early notification,
  overrun, one-shot, self-delete, Delete/Close and initialization-failure paths.
  Compare the candidate using the full 20-trial resource and tail protocols,
  with the existing CPU, switching, latency, lifecycle and resource gates.

The three-pair resource evidence supports this experiment. Production
selection requires the candidate's own measurements and review.

## Reproduce

From this report’s source revision, with the same compiler and CPU affinity:

```sh
ent_base=3405777718fe22469404391b6765ee9a1f75a593
ent_tmp=$(mktemp -d)
git show "$ent_base:test/perf_timer_scale.c" > "$ent_tmp/before.c"
python3 scripts/gen_ent_msg.py --input msg/ent.msg \
  --header "$ent_tmp/ent_msg_gen.h" --source "$ent_tmp/ent_msg_gen.c" \
  --extension-symbol ENT_INIT_HANDLE_ALLOCFAIL --extension-symbol ENT_TMR_IN_USE \
  --extension-lookup iENT_MsgExtensionText
for version in before after; do
  source="$ent_tmp/before.c"
  if [ "$version" = after ]; then source=test/perf_timer_scale.c; fi
  cc -O3 -DNDEBUG -std=gnu99 -Wall -Wextra -DENT_TIMER_TEST_HOOKS=1 \
    -Iinc -Icomm -I"$ent_tmp" "$source" test/test_runtime_stub.c \
    comm/utl_timer.c comm/utl_thread.c comm/utl_dll.c -pthread -lrt \
    -o "$ent_tmp/$version"
done
for count in 1 16 64; do
  for period in 1000 20000 1000000; do
    for trial in 1 2 3; do
      order="before after"
      if [ "$trial" = 2 ]; then order="after before"; fi
      for version in $order; do
        taskset -c 0,1 "$ent_tmp/$version" us "$count" "$period" 4000 \
          > "$ent_tmp/$count-$period-$trial-$version.txt" || exit 1
      done
    done
  done
done
taskset -c 0,1 python3 scripts/timer_baseline.py --binary "$ent_tmp/after" \
  --output-dir "$ent_tmp/resource" --profile t08 --trials 1
taskset -c 0,1 python3 scripts/timer_baseline.py --binary "$ent_tmp/after" \
  --output-dir "$ent_tmp/tail-1" --scenario us:1:1000000 \
  --duration-ms 105000 --min-intervals 100 --trials 1
taskset -c 0,1 python3 scripts/timer_baseline.py --binary "$ent_tmp/after" \
  --output-dir "$ent_tmp/tail-16" --scenario us:16:1000000 \
  --duration-ms 10000 --min-intervals 100 --trials 1
```

Use `parse_result` and `validate_trial` from the current collector to verify raw paired output. Preserve initial and final measurements independently. For production-wait evaluation build the corrected benchmark against each runtime variant, keep the same host, flags, affinity and duration, and execute the full 20-trial resource and timing-tail protocols in the design document. Keep existing lifecycle, sanitizer, ARM64, ABI and resource gates.
