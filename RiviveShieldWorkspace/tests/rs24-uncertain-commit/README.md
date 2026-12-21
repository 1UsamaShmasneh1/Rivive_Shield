# RS-24 W13 | Uncertain SQLite commits on Windows

These two CTest cases ask whether an unconfirmed COMMIT can be mistaken for
success, retried, or used to authorize a repair. Each case runs a control and a
fault trial on separate files. Both must prove the API result and durable state
in the same run.

| Case | Operation under observation | Required fault result after reopening |
| --- | --- | --- |
| `RS24_W13_booking_uncertain_commit` | Second non-overlapping request for one room | No creation result, both bookings present exactly once, revision 2 |
| `RS24_W13_incident_uncertain_commit` | Approval preparation before dispatch | No save receipt or processed count, one unclaimed preparation, history through version 5 |

## Source and build boundaries

Use Windows x64 Developer PowerShell for Visual Studio, MSVC C++17, Git, CMake
3.20 or later, Ninja and CTest. Build in Release with the checkout's SQLite 3.54.1.

- RS-24 base `d7448c4023cc7640bfcc2de76a49f827c3419c31` supplies
  `RiviveShieldWorkspace/BookingBackend`, `RiviveShieldWorkspace/third_party/sqlite`
  and the existing tests.
- The external W13 kit supplies RS-18 at
  `4400e5326a83e3b66b9b7ded855a45afcfd210ca`. Its `rs18/RiviveShieldWorkspace`
  contains the Incident store, codec, state machine, orchestrator and scripted
  executor dependencies. Its `rs18/docs/design-proposals/Rivive_Shield_UML_Proposal_P3`
  supplies the contract, schema and state policy.
- `kit/rs18/CMakeLists.txt` includes `kit/cases/CMakeLists.txt`. With
  `RS24_WITH_W13=ON` the latter adds this directory under `rs24-cases/w13`.
  The executable links `rs24_review_booking` and `rs24_review_core` and inherits
  SQLite, the P3 header, the existing Incident codec and bcrypt. It uses
  `/W4 /WX /permissive-` and runtime checks that remain active with `NDEBUG`.
  No existing build file changes or `RS24_SQLITE_TESTING` definition are needed.

The earlier lost-reply regressions stay in their existing executables.
`RS24_booking_uncertain_receipt` uses the post-save test seam in ORIGINAL.
`rs18_sqlite_lost_final_receipt` discards a successful final save receipt in
BASELINE and VERIFY. W13 exercises SQLite's COMMIT error path directly and
moves the Incident fault to the point before a dispatch claim.

## Reproduction with the external kit

Verify the supplied ZIP against the sender's SHA-256 before extracting it.
Use an unmodified kit and a fresh external work directory. In Developer
PowerShell set `$repo` to the absolute checkout root, `$kit` to the extracted
`input/kit` and `$work` to its sibling `work` outside Git. For ORIGINAL set
`$toolchain` to the existing vcpkg.cmake and `$installed` to the existing
parent of `x64-windows`. Keep prior runs and their logs. Run each phase once
when authorized. After any test source change start again in a fresh work
directory.

```powershell
$ErrorActionPreference = 'Stop'
function Invoke-RS24Phase([string]$Mode) {
    $options = @("-DREPO=$repo", "-DWORK=$work", "-DMODE=$Mode")
    if ($Mode -eq 'ORIGINAL') {
        $options += @("-DTOOLCHAIN=$toolchain", "-DINSTALLED=$installed")
    }
    cmake @options -P "$kit\Run-Checks.cmake"
    if ($LASTEXITCODE -ne 0) { throw "$Mode failed with $LASTEXITCODE" }
}
Invoke-RS24Phase CHECK
Invoke-RS24Phase BASELINE
Invoke-RS24Phase VERIFY
Invoke-RS24Phase ORIGINAL
```

The driver configures Ninja Release and builds each phase externally with
`cmake --build <phase>/build --parallel 4`. Expected coverage is 14 existing
tests for BASELINE, those 14 plus the two cases here for VERIFY, and the
separate 39-test ORIGINAL project suite with vcpkg installation disabled.
The four standalone calibration trials run outside CTest in BASELINE and
VERIFY. Read the phase logs, including `calibration.log` and `suite.log`.

VERIFY already performs the following repetition. For a separate diagnostic
run against a completed build, the equivalent command is

```powershell
ctest --test-dir "$work\VERIFY\build" -C Release -j 1 --no-tests=error -V -R "^RS24_W13_" --repeat until-fail:10
if ($LASTEXITCODE -ne 0) { throw "Repeat failed with $LASTEXITCODE" }
```

Review the two suite runs and ten repetitions per case in `VERIFY/logs`.
Require 22 distinct IDs across `suite.log`, `repeat.log` and the corresponding
`rounds.csv` entries. The driver also checks three invalid invocations in
`invalid.log`. Keep diagnostic output separate from the driver's evidence.

## Fault and observation window

The [SQLite WAL hook contract](https://www.sqlite.org/c3ref/wal_hook.html)
places the callback after commit and release of the write lock. An error can
still reach the originating statement. The kit's `cases/WalCalibration.cpp`
expects exec codes 0 and 10, prepared step codes 101 and 1, and finalize codes
0 and 10 for control and injection respectively. Those codes belong to the
calibration program. The repository tests measure the callback return and
public API responses. They make no claim about unobserved internal return codes.

Each invocation generates 16 random bytes with BCryptGenRandom and renders
32 lowercase hex digits. A new directory under TEMP holds two synthetic
databases. Each trial closes its InitializeNew instance before capturing the
OpenExisting writer. A scoped auto-extension selects one read/write main file
by full path, ignores memory databases and readers, and unregisters just its
own initializer. The repository owns the borrowed handle.

After seeding, statement tracing counts BEGIN IMMEDIATE attempts, top-level
writes, COMMIT and any attempted ROLLBACK. The update hook records actual
main-table changes in order. Trigger trace comments and validation SELECTs
do not count as writes. The test cross-checks the connection's change count.
On the selected writer, a single main WAL callback with positive pages after
COMMIT returns SQLITE_OK in control or SQLITE_IOERR (10) in the fault trial.
An extra call fails the test. The callbacks run no SQL. This replaces the
connection's auto-checkpoint handler, so the hook is confined to the disposable
writer and removed after the operation. The test requires autocommit, no
outstanding transaction or statements, and observes writer closure.

## Booking evidence

Only the room is seeded by direct SQL. Both trials use identical synthetic
intervals, IDs, labels and millisecond times. The first create must return
created=true at version 1. Preserve its entire snapshot row. Observe the
second create once, requiring one BEGIN IMMEDIATE, one INSERT into bookings,
one COMMIT and one WAL notification. Control must return the expected booking
with created=true at version 2. Injection must return OutcomeUncertain with
no BookingCreateResult, including no created=false response. There is no
resubmission. Check the room, both complete typed rows and revision 2 on
independent SQL and repository reopens.

## Incident evidence

A fresh orchestrator reconciles before processing exit, audit, diagnose and
plan at revisions 0 through 3. Each step checks the candidate, receipt and
published record. The plan uses a recent millisecond clock, a future expiry
and bounded steady-clock drains. Both trials reach AwaitingApproval with
recordVersion 4, incident.revision 4 and four history entries.

The observer delegates real save, load, claim and retirement calls unchanged.
It copies the approval candidate, expected version and actual result. Only
save(expected 4, candidate 5) receives the WAL hook. The required row changes
are INSERT approvals, INSERT attempts, UPDATE incidents, INSERT accepted_events,
INSERT record_history, followed by COMMIT and one WAL notification.

- Control requires a preparation receipt. Claim advances to recordVersion 6
  and incident.revision 5. One scripted Applied result reaches Verifying at
  7 and 6. These later transactions are outside the preparation measurement.
- Injection requires OutcomeUncertain from save and processPending, neither
  success alternative, durable=false, repairsBlocked=true and the visible
  error. The confirmed view stays at version 4. A second drain without enqueue
  must remain blocked without additional SQL, save, load, claim or observation.
- On independent reopen before reconciliation, the approval event occurs once.
  Prepare advances only recordVersion. The incident remains AwaitingApproval
  at revision 4 with one Prepared attempt, NULL claim time, no termination,
  claim, execution or verification. Compare the five expected canonical
  records, event digests, times, typed relational rows and API load/history.
  For the missing receipt, bound the stored time by the real save call and
  preserve that time for the next comparison. Compare history by version
  because scripted claim and wall-clock save timestamps can differ.
- A new controller retires the preparation with ControllerRestart at version 6.
  The PlanInvalidated event moves the incident to Diagnosing at version 7,
  revision 5. Check these writes separately, reopen again and preserve the
  earlier snapshots. The summary's version, history and blocked flag refer
  to the fault trial before reconciliation.

Call-order letters denote pending load (P), save (S), load (L), claim (C),
scripted observe (O) and termination (T). The control requires SLCOLS, the
fault trial S and reconciliation PTLS. Attempts are counted before delegation,
including rejected claims. The linked nonvirtual executeOnce is inferred from
its initial load, claim, observe sequence and persisted effects. It is never
intercepted. Start, graceful stop and force stop fail immediately.

## Integrity, output and limits

After closing each writer, a separate SQLITE_OPEN_READONLY connection compares
sqlite_schema, application_id and user_version against the pre-operation
snapshot. Require quick_check and integrity_check to return exactly ok and
foreign_key_check to return no rows. A separate OpenExisting scope checks
the repository view. No manual checkpoint or repair precedes readback.
Cleanup checks the private path and removes only the two known databases,
their SQLite sidecars and the empty run directory after closing handles.

The executable accepts exactly `--case booking` or `--case incident`. Exit 2
rejects other arguments before creating files or hooks. Exit 1 reports
`W13_FAIL` with case, phase, reason, expected and actual values. Exit 0 requires
a single final `W13_PASS` after both trials and cleanup. The writes field counts
injected row changes and retry counts extra attempts of the user transaction.
The integrity flag covers independent checks across both trials and, for
Incident, the additional restart readback.

This experiment does not simulate power loss, a transaction spanning both
databases or a real repair executor. It uses no live process or network action.
