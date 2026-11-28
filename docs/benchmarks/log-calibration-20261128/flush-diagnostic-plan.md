# Fixed ordinary backlog mechanism diagnostic (baseline only)

Use the public log sources from the frozen calibration revision with
a Linux-only linker wrapper counting explicit file fflush calls. No
production source changes, no selected optimization, no admission
evidence. The wrapper does not count writes done inside libc/fclose.

Create one fresh buffered handle, batch=256/interval=0, 4,097 fixed
64-byte INFO records, all accepted with an owner test holding the
ordinary file-I/O lock until the entire equal backlog is queued.
Two normal release cases:

- closing: owner calls close in a thread; wait under the queue lock
  for its stop predicate, then release the file-I/O lock.
- active: release the file-I/O lock while the same existing buffering
  remains enabled, wait for the accepted queue to drain, then close.

In both cases verify exact IDs/body and the final partial batch after
successful handle and service close. Record exact charged backlog
bytes, explicit fflush count, release-through-close wall and process
CPU. The active case includes queue polling; the closing case has
owner-join scheduling. They are different lifecycle workloads, not
a candidate speed comparison. Fixed five alternating pairs, same
CPU affinity and tmpfs; never re-run to select favorable timing.
Expected mechanism counts (not yet measurements) closing=4097 and
active=16, with remaining record written by fclose. Neither outcome
can substitute for the natural-workload acceptance gates.
