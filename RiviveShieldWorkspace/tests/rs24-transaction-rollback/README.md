# RS-24 W10 — transaction rollback after SQLite constraint failure

This isolated Windows x64 Release test checks W10 in the RS-24 Windows test matrix. It is not a production change and does not demonstrate cross-database atomicity, power-loss durability, or acceptance of the complete repository.

## Pinned inputs

- RS-24 base: `454bf28ac7b5bcaacbcee6c1f62f5f707ab4d850` (`test/rs24-incident-version-overflow`).
- RS-18 local sources: `4400e5326a83e3b66b9b7ded855a45afcfd210ca`.
- External kit: `RS24-W10-Ameen-Kit-454bf28a.zip`.
- Archive SHA-256: `A0CBB328ED7C1D0911DCA3C6405177AEA38DD689F94C71890D2FC953988CAA7A`.

The archive, its RS-18 sources, build products, evidence, and synthetic databases stay outside Git. Use the supplied manifest checks (27 file digests, 19 Git blob IDs) before running the kit. Use MSVC x64 Developer PowerShell, CMake, Ninja and the SQLite sources embedded in the pinned checkout. The external kit compiles both stores and links W10 to its existing `rs24_review_store` and `rs24_review_booking` targets; no second SQLite library or test-only production switch is enabled. The ordinary project build does not register W10 automatically.

## Cases and evidence

- `RS24_W10_booking_constraint`: a control database proves a nonoverlapping request can succeed. A separate database has the original booking and room. A temporary AFTER INSERT trigger on the real writer targets only the new request. Its duplicate primary-key insertion uses INSERT OR FAIL. The real creation API must reject with Conflict and "booking constraint rejected", without a successful creation result. The database, original revision and booking must survive unchanged. A new successful request must receive the next revision and survive reopening.
- `RS24_W10_incident_constraint`: the initial record is saved through the real API, and a valid AppendObservation is constructed using the state machine. A separate control database proves the proposal is valid. The writer's temporary AFTER INSERT trigger on record_history targets only the chosen incident/version 2 and introduces a duplicate primary-key violation. The real save must reject with Conflict and "Incident integrity constraint", without a receipt. Ordered trace and write hooks must show evidence, incidents, accepted_events and history writes followed by the trigger and rollback. The initial record, history and receipt must remain unchanged after reopening; a different valid observation must persist at version 2 without any rejected identities.

Each case calibrates the constraint separately using a temporary on-disk database. It checks the extended primary-key error 1555 immediately after the failing SQLite step and verifies that both an earlier write and the trigger-source row remain visible while the transaction is active. Only this calibration performs a manual rollback. The repository cases never manually roll back or alter the persistent schema. A scoped SQLite auto-extension captures exactly one matching real writer and is cancelled before use. The hooks record statement execution and actual writes, commit and rollback; statements alone do not establish successful writes. Before any further reads or repository destruction, the rejected call must have exactly one rollback hook, zero commit hooks and restored autocommit. Independent read-only typed snapshots compare the main schema and all table rows (including storage classes, NULL, timestamps, text and bytes). Reopen through the real repository, check integrity and foreign keys, and verify successful follow-up writes. Cleanup only removes unique directories created by the current test. Failure preserves temporary test directories for diagnosis. The final marker is emitted only after checks and cleanup succeed.

## Reproduce

In Developer PowerShell x64, set the following to actual absolute paths: `$repo` = verified checkout, `$kit` = verified extracted W10 kit, `$work` = new external evidence directory. Use the official commands; check each exit code immediately.

```powershell
cmake "-DREPO=$repo" "-DWORK=$work" -DMODE=BASELINE -P "$kit\Run-Checks.cmake"
if ($LASTEXITCODE -ne 0) { throw 'BASELINE failed' }

cmake "-DREPO=$repo" "-DWORK=$work" -DMODE=VERIFY -P "$kit\Run-Checks.cmake"
if ($LASTEXITCODE -ne 0) { throw 'VERIFY failed' }
```

BASELINE is expected to discover and pass eight existing tests. VERIFY is expected to discover and pass ten tests, then execute ten independent invocations of each W10 case. The kit's checker requires one correct success marker per invocation and twenty distinct run IDs. Inspect raw suite/repeat logs and actual observations, not the summary alone. Use a fresh external WORK path for retries; preserve every prior log.

To diagnose a specific test after a successful configure/build:

```powershell
ctest --test-dir "$work\VERIFY\build" -C Release -R '^RS24_W10_booking_constraint$' -V --no-tests=error
ctest --test-dir "$work\VERIFY\build" -C Release -R '^RS24_W10_incident_constraint$' -V --no-tests=error
```

The separate original project suite must also be built and executed in Windows x64 Release using the proven vcpkg configuration (reference: 39 tests). These runs are distinct from the kit. Record actual results, failed attempts, and limitations in the supplied report template. No task is Ready for Review until the required tests, review and remote Git SHA verification pass.
