# Unreleased core fixes

- `ENT_DbCloseHandle` only clears `txnActive` when the pre-close `ROLLBACK`
  succeeds. If the backend close is retryable after a rollback failure, the
  restored handle still owns the transaction and the caller can retry close.
- SQLite `cacheSizeKib` is expressed in KiB: positive values are converted to
  SQLite's negative KiB form and negative values pass through unchanged. Zero
  returns `ENT_DBS_BAD_PARAMS` instead of being passed through with page-count
  semantics.
- Joinable-thread wait/close detects completion-wait failure, restores the
  retryable tid/record state, and reports a thread whose start wait failed
  without running its callback as `ENT_THRD_CREATE_FAILED` when reaped.
- `ENT_DbCloseHandle` reports retryable synchronization-teardown failures as
  `ENT_DBS_IN_USE` and keeps the configuration strings until every
  synchronization object is destroyed, so a restored handle stays usable for a
  retry close.
- SQLite parameterized result materialization now treats a NULL
  `sqlite3_column_text()` for a non-NULL cell as `ENT_DBS_ALLOC_FAILED` and
  does not invoke the result callback with a fabricated empty string.
- SQLite session options now report `sqlite3_busy_timeout()` failures and
  journal-mode `sqlite3_finalize()` failures as `ENT_DBS_EXEC_FAILED`.
- All UTL lock and condition-variable init APIs clear the caller's output
  handle before allocation; allocation failure leaves it NULL.
- `ent_thread` uses `UTL_LOCK` / `UTL_CV` for the Windows joinable-thread start
  barrier as well; Windows completion still waits on the native thread handle.
  No public API or lifecycle contract changes.
- Concurrent `ENT_LogCtxInitHandle` calls reserve the empty context before
  allocating a handle. Only one initializer succeeds; failures release their
  reservation for retry. Explicit logger output slots are cleared on failure;
  close a live handle before reusing its variable.
- `ENT_LogCtxClose` completes context destruction after a completed logger I/O
  failure and still returns `ENT_LOG_IO_FAILED`. Do not retry that old context
  pointer. Incomplete background-worker teardown retains a retryable context.
- Existing exported message arrays retain their original 131 entries, count and
  order for binary compatibility. New message codes are resolved through a
  generated library-internal lookup used by `ENT_MsgText`; use that API rather
  than treating the compatibility array as a complete catalog of newer codes.
- A concurrent `UTL_TimerClose` returns the new `ENT_TMR_IN_USE` error while
  another close is active. Wait for that close to finish before retrying.
- A duplicate `ENT_Run` on a running instance returns
  `ENT_SYS_ALREADY_INITIALIZED`. Runtime handle allocation failure returns the
  new `ENT_INIT_HANDLE_ALLOCFAIL` error. Existing message-code values are retained.
- Stop and realtime attribute entry rely on the locked admission check instead
  of reading the stop flag again without synchronization. Calls admitted before
  stop may finish; owners must fence new calls against close.
- MySQL prepared results that are truncated or exceed their bound column buffer
  return `ENT_DBS_RESULT_FAILED` without delivering partial results. Successful
  field copies use validated lengths and append their own terminator.
- Socket accept restores the peer-address buffer capacity before each EINTR
  retry. `UTL_Bind` definitions explicitly carry the public export annotation.
- Condition-variable documentation now specifies Windows-only RW-lock waits;
  POSIX RW-lock waits return `ENT_UTHD_UNSUPPORTED_LOCK`.

- PostgreSQL raw and parameterized read callbacks now preserve SQL NULL as
  a NULL cell pointer, distinct from a non-NULL empty text string, matching
  the other supported backends. Callers that assumed every PostgreSQL cell
  was a string must check for NULL before dereferencing it. Callback storage
  remains borrowed for the callback duration; API signatures and ABI are
  unchanged.
- SQLite, MySQL and PostgreSQL parameterized reads and writes now bind a
  zero-length `ENT_DB_PARAM_BLOB_E` as an empty binary value, even when its
  data pointer is NULL. Callers that used a NULL data pointer and zero-length
  BLOB to mean SQL NULL must use `ENT_DB_PARAM_NULL_E` instead. Public API
  signatures and type layouts are unchanged.
- SQLite parameterized single-statement write callbacks now match the raw
  write contract: report zero when the connection's total change count is
  unchanged (including ordinary DDL and transaction control), otherwise
  use SQLite's direct change count. A later rollback does not revise
  earlier statement callbacks.
- SQLite parameterized reads and writes now require one preparable statement
  per call. Ordinary trailing separators, whitespace and comments remain
  accepted. Calls that do not satisfy the single-statement contract return
  `ENT_DBS_PREPARE_FAILED` before binding, stepping or the result callback,
  rather than silently ignoring remaining SQL text. Call each statement
  separately; raw API and other backend behavior are unchanged.

## DB handle migration from historical auto-replacement

`ENT_DbInitHandle` requires a caller-initialized NULL slot. It rejects a non-NULL
slot with `ENT_DBS_IN_USE` without dereferencing, replacing or closing it. Code
that relied on initialization implicitly replacing a live handle must first call
`ENT_DbCloseHandle`, verify successful closure, then initialize a new handle.
Do not pass an uninitialized local handle as the output slot.

## Follow-up result and concurrency checks

- MySQL prepared-result collection rejects both extra and missing fetched rows
  relative to the driver's buffered count with `ENT_DBS_RESULT_FAILED`; no partial
  result callback is invoked. Empty-result mismatches follow the same rule.
- Concurrent `ENT_SetRtAttributes` calls on one runtime serialize the native
  updates and last-attempt snapshot. On Linux, scheduling/affinity still target
  the calling thread. They do not configure all workers in the runtime.
- Logger-close migration now has a compiled owner helper and an executable
  example: clear the context slot after success or completed I/O error; preserve
  it after incomplete worker-stop failure. No public API/ABI or message code is
  added by this follow-up.
