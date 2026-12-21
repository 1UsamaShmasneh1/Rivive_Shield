# RS-24 W11 and W12 | Windows process crash recovery

Run these four CTest cases with the external RS-24 W11/W12 kit. Each case uses a new
32-digit lowercase hex run ID and its own control and trial databases under TEMP.
Only the room fixture uses a direct SQL insert. All bookings and incident versions
use the real production repositories. The original project suite stays separate.

| CTest name | Target call and barrier | Required state on both reopens |
| --- | --- | --- |
| RS24_W11_booking_before_commit | createIfAvailable, COMMIT preparation | Room A and only b1, revision 1 |
| RS24_W11_incident_before_commit | save(candidate, 1), COMMIT preparation | Detected v1, only e1, event1 and the original history row |
| RS24_W12_booking_after_commit | createIfAvailable returned created=true | Room A, b1 and exactly one b2, revision 2 |
| RS24_W12_incident_after_commit | save returned the v2 SaveReceipt | One Detected incident, both evidence rows, both events and both immutable history snapshots |

## Reproduce

Use Windows x64 Developer PowerShell, MSVC C++17, CMake 3.20 or later, Ninja,
Git and the checkout's SQLite 3.54.1. Use Release throughout.

- RS-24 base `a1c6fb16789bfdde7bd788fd8ee33d5668774377`
- Kit RS-18 sources `4400e5326a83e3b66b9b7ded855a45afcfd210ca`
- `RS24-W11-W12-Ameen-Kit-a1c6fb16.zip` SHA-256
  `7DB93A8D74E8FAB661FFDE66A8FD9C77FE71AA3988DE886425C204D89A511020`

Verify the archive before extraction. Set absolute paths for the checkout root
`$repo`, unmodified extracted kit `$kit`, and fresh external `$work`. For ORIGINAL
set `$toolchain` to the proven W10 vcpkg.cmake and `$installed` to the directory
containing its x64-windows dependencies. Preserve old attempts and logs. Never
reuse an existing phase directory. Run each phase only after reviewing the previous one.

```powershell
cmake "-DREPO=$repo" "-DWORK=$work" -DMODE=CHECK -P "$kit\Run-Checks.cmake"
if ($LASTEXITCODE) { throw 'CHECK failed' }
cmake "-DREPO=$repo" "-DWORK=$work" -DMODE=BASELINE -P "$kit\Run-Checks.cmake"
if ($LASTEXITCODE) { throw 'BASELINE failed' }
cmake "-DREPO=$repo" "-DWORK=$work" -DMODE=VERIFY -P "$kit\Run-Checks.cmake"
if ($LASTEXITCODE) { throw 'VERIFY failed' }
```

Expect 28 file digests, 19 Git blobs, 10 baseline tests and 14 VERIFY tests.
Inspect VERIFY/logs/suite.log and repeat.log against rounds.csv for four suite
runs and ten additional runs per case, all 44 IDs distinct. To diagnose one case,
use CTest with a separate external TEMP and TMP directory, for example
`ctest --test-dir "$work\VERIFY\build" -C Release -V -R '^RS24_W11_booking_before_commit$' --no-tests=error`.
The executable under VERIFY/build/rs24-cases/w11-w12 accepts `--case` followed
by one exact case suffix in the table (omit RS24_W11_ or RS24_W12_). No arguments,
`--case unknown` and `--case booking_before_commit extra` must each return 2
without a success marker. Internal child roles require the parent's live channel.

```powershell
cmake "-DREPO=$repo" "-DWORK=$work" -DMODE=ORIGINAL "-DTOOLCHAIN=$toolchain" "-DINSTALLED=$installed" -P "$kit\Run-Checks.cmake"
if ($LASTEXITCODE) { throw 'ORIGINAL failed' }
cmake "-DREPO=$repo" "-DWORK=$work" -DSTATUS=PREFLIGHT -P "$kit\Pack-Evidence.cmake"
if ($LASTEXITCODE) { throw 'PREFLIGHT failed' }
```

Check the 39 original results, including both older booking crash cases and the
incident open/recovery cases. Complete the external Arabic report. PREFLIGHT
checks logs only. Final delivery requires separate remote commit verification.

## Evidence and failure semantics

The parent first proves that the second operation persists in a separate control.
It closes all connections after checking the trial seed through the API and typed
SQL. Inputs derive from the run ID and fixed times. The incident candidate uses
the state machine's AppendObservation transition. Receipt times belong to each
individual database. No request is retried.

The parent starts its own executable suspended, binds the PID to a fresh mapping
and event for that run and role, assigns a kill-on-close job, then resumes it.
No child accepts a database path or PID. A scoped SQLite auto-extension captures
only the matching OpenExisting writer and is cancelled before observation.
The trace must show BEGIN IMMEDIATE. The update hook must then show one insert
into main.bookings or, in order, an evidence insert, incidents update,
accepted_events insert and record_history insert in main.

- W11 parks in the authorizer while SQLite prepares COMMIT. The parent requires
  no execution trace for COMMIT, no commit or rollback hook and no returned result.
  It terminates the live worker through its creation handle and verifies exit 111.
- W12 requires the actual matching API result, restored autocommit, one traced
  COMMIT, one commit hook and zero rollbacks. The worker sends all returned fields
  and parks with the store open. The parent verifies the fields and exit 112.

The signal uses shared memory and an event, independent of stdout. The parent
waits up to 15 seconds per report and 5 seconds for exit. The worker's own
25-second barrier timeout is a failure. CTest limits each case to 60 seconds.
The parent retains the dead worker handle until the distinct reader exits zero.
Only that reader reopens the trial after termination. It uses OpenExisting and a
separate read-only WAL-aware connection twice, with a full close between passes.

Both passes compare all fixture values, SQLite storage classes, NULLs, schema
digest, application ID, user version and journal mode. They require one quick_check
row of ok, no foreign_key_check rows and reads through SQLITE_DONE. Checks include
canonical incident JSON, event hashes, exact receipt times and all nine unrelated
incident tables being empty. Logs show the signal tick, ordered writes, returned
fields, PIDs, exit and readback. Only the parent emits RS24_CRASH_PASS after
successful verification and cleanup. On failure inspect RS24_CRASH_FAIL and
the retained external run directory. Preserve failed logs before retrying.

Scope is abrupt termination of the owned writer on Windows x64. These cases
do not test power loss, ambiguous commit outcomes, cross-store atomicity, target
identity policy or general schema validation. They do not close project review items.
