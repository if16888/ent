# Initial PR CI triage

The frozen benchmark source/binary and the original 320 natural
observations remain unchanged.

- [First ARM64 attempt](https://github.com/if16888/ent/actions/runs/46101252554/job/140843967130):
  configure/build succeeded; all log tests and new benchmark/collector
  tests passed. The unchanged timerfd integrated fixture failed its
  resource-count assertion in iteration 0. The public base's ARM64
  workflow had passed. One targeted same-SHA failed-job retry
  [passed](https://github.com/if16888/ent/actions/runs/46101252554/job/140844517046).
  No timer changes; the precise cause of the first count difference
  was not established.
- [Win32](https://github.com/if16888/ent/actions/runs/46101252609/job/140843967735)
  and [Windows x64](https://github.com/if16888/ent/actions/runs/46101252609/job/140843967660)
  first attempts both compiled and passed preceding tests, then timed
  out at exactly the existing 180-second performance-smoke bound on
  perf_ent_log.exe. The original helper redirected both output pipes,
  waited for process exit, and only then called ReadToEnd. The calibrated
  eight-cell smoke emits 6,227 stdout bytes on the local Linux run,
  consistent with a blocked Windows pipe rather than the benchmark
  completing and reporting an error. Do not rerun the same failing
  Windows revision or hide the metrics.

The narrowly scoped runner correction starts asynchronous readers for
both pipes before waiting, shares the original 180-second deadline
between process exit and both stream completions, prints both full
streams, and preserves nonzero exit failure and disposal. It also
explicitly includes the log benchmark's partial-start, accounting and
collector self-tests in the existing Windows test selection.

There is no change to shipped library code, frozen harness, performance
thresholds, required jobs, or allowed timeout. PowerShell is not
installed in the local Linux environment; native Windows CI is
required to verify the runner correction. This directly addresses
the integration blocker discovered by the existing gates.
