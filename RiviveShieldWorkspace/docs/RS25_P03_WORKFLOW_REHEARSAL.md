# RS-25 | P03 Recovery Workflow Contract Rehearsal

## Scope & Intent
Isolated sequence contract rehearsal (`P03SequenceRehearsalRunner` in an anonymous namespace inside `RecoveryP03WorkflowTests.cpp`) for P03 (`TC-RS25-P03` and `TC-RS25-N07`).
This runner is a **sequence contract rehearsal**, NOT a production orchestrator and NOT a test of a real orchestrator.
Production P3 contracts, `PlanPolicy::revalidate`, `revalidateAfterConfirmedClaim`, SQLite bindings, and app code are untouched.

## Covered Cases
- `P03-01`: Confirmed start reaches `Verifying` (one stop, one start, explicit dispatch/confirmation ordering, `NeedsReview` -> `AwaitingApproval` -> `Executing` -> `Verifying`).
- `P03-02`: Rejected before `COMMIT` -> zero executions.
- `P03-03`: Uncertain commit -> zero executions and no retry.
- `P03-04`: Same-attempt duplicate and a new runner loaded with a durable snapshot and the matching historical receipt: the receipt is rejected specifically for missing current-cycle confirmation; no second execution.
- `P03-05`: Confirmed receipt with identity change, non-fresh live read, or expired plan -> zero executions.
- `P03-06`: Unconfirmed stop outcome or missing stop observation -> DB check not eligible and zero start executions.
- `P03-07`: `Failed`, `Inconclusive`, `NotRun`, unconfirmed writers, wrong DB key, wrong process identity (session, generation, PID or creation token), and audit timestamps outside the confirmed-stop interval -> stays `NeedsReview` with zero start executions.
- `P03-08`: DB check passes, but stop approval reused, start approval missing/rejected, or start claim unconfirmed -> zero start executions.

- P03-01 negative confirmation checks: no outcome, unknown outcome, wrong attempt or wrong process keep Executing without a second start.

## Build & Run Commands
Run from repository root in x64 Developer PowerShell using build dir `RiviveShieldWorkspace/out/build/rs25-p03-test-x64` with `-G Ninja -DCMAKE_BUILD_TYPE=Release -DRIVIVE_BUILD_APP=OFF` and `ctest --test-dir $build -C Release --output-on-failure --no-tests=error`.

## Explicit Boundaries
- GUI/app integration: NOT RUN
- Actual SQLite/claimDispatch: NOT RUN
- Production orchestrator / real `Recovered`: NOT RUN
