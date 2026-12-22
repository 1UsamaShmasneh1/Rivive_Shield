# RS-24 | Incident schema compatibility and history integrity

These six Windows x64 Release regression tests exercise the real
`SqliteIncidentRepository` and Incident codec in the external RS-18 snapshot
`4400e5326a83e3b66b9b7ded855a45afcfd210ca`. The RS-24 parent
`1af28b87c83aa06422aaab4323ae41a1e937d657` supplies SQLite 3.54.1
and the existing tests. The supplied target links only `rs24_review_store`
and its transitive dependencies. Checks run under `NDEBUG`.

## Reproduction

Use the W04/W22 kit with archive SHA-256
`7E155A6381D32562BC257B543F9C089374544EC0255C77F9CC8FC5313B0EF9D2`.
In x64 Developer PowerShell, set `$repo` to this checkout, `$kit` to the
verified extracted kit and `$work` to a fresh absolute directory outside
both. Use the existing `$toolchain` (vcpkg.cmake) and `$installed` (parent
of x64-windows). Keep previous logs when changing any of these three files.

```powershell
$common = @("-DREPO=$repo", "-DWORK=$work")
$driver = Join-Path $kit 'Run-Checks.cmake'
foreach ($mode in 'CHECK','BASELINE','ORIGINAL') {
    $options = $common + @("-DMODE=$mode")
    if ($mode -eq 'ORIGINAL') { $options += @("-DTOOLCHAIN=$toolchain","-DINSTALLED=$installed") }
    cmake @options -P $driver
    if ($LASTEXITCODE -ne 0) { throw "$mode failed" }
}
cmake @common -DMODE=VERIFY -P $driver
$verifyExit = $LASTEXITCODE
Get-Content -LiteralPath "$work\VERIFY\logs\phase.log"
$exe = Join-Path $work 'VERIFY\build\rs24-cases\w04-w22\rs24_schema_metadata_tests.exe'
```

VERIFY builds with Ninja, runs 16 existing and six new CTest cases, repeats
each new case three times in isolation and checks three invalid invocations.
Inspect `suite.log`, `rounds.csv`, the individual logs and `invalid.log` under
`VERIFY/logs`. The driver intentionally returns nonzero on PRODUCT_GAP.
The executable returns 0 for SM_PASS, 3 for SM_GAP, 1 for SM_ERROR and 2
without a marker for invalid arguments. A product failure stays visible
in CTest. Setup, observation and cleanup errors invalidate the result.

## W04

The existing ORIGINAL tests both passed. `RS24_booking_schema_compatibility`
rejects version 9 without changing it and rejects a version-1 database
missing the overlap trigger. `RS24_booking_open_modes_and_corruption` checks
a missing file, byte preservation of a corrupt file and refusal to initialize
over it. ORIGINAL's Incident opener is a separate implementation. Its
`history_corrupt_snapshot` tests decoding directly.

Each new case verifies a synthetic incident saved with InitializeNew and
read back with OpenExisting. The incompatible file must fail in the
constructor. The test probes read/write access and the identity query,
then compares the closed file, schema and rows across the attempted open.

- `newer_schema` starts from a second, independently readable store,
  changes only user_version from 1 to 2 and verifies the resulting snapshot.
- `unrelated_schema` creates only unrelated(41, 'isolated-sentinel') with
  WAL, application_id 1381184053 and user_version 1. It verifies these
  values on the writer and independently after close. A later loadPending
  error cannot satisfy the constructor requirement.

## W22

Real saves create versions 1 and 2 of one synthetic incident with a new
observation per version. The test compares receipts, timestamps, event
digests, typed SQL rows and canonical records. The original and a second
control populated by INSERT both pass load, loadPending, history and a
real save from 2 to 3, followed by readback. Each trial inserts the same
reference rows in foreign-key order in a fresh initialized schema. Only
target_key follows the local path. Original commit times and accepted event
hashes stay intact. Only the second history JSON changes during insertion.
No triggers, constraints or history protections are removed.

| Case | Change to snapshot 2 | Direct codec check |
| --- | --- | --- |
| truncated_json | Remove the final closing brace | Incomplete JSON |
| oversized_json | Extend one synthetic sanitizedMessage to 1,048,577 total UTF-8 bytes | Round-trip at 1,048,576, reject one byte above |
| id_mismatch | Change only incident.id from sample-incident-1 to sample-incident-2 | Alternate ID decodes and round-trips |
| unknown_enum | Replace Detected with UndefinedStatus in JSON only | Unknown enum refused |

Each read must return an explicit error, including the history page covering
both versions. An independently seeded twin receives the exact valid
version-3 candidate once with expectedRecordVersion 2. No receipt, retry,
partial write, new version or dispatch is allowed. The SQL monitor observes
statement starts, update callbacks, change totals and close events. A
read-only snapshot compares schema, pragmas, storage classes and all 13
tables including exact text bytes. The logs include SHA-256 digests,
quick_check, integrity_check and foreign_key_check. Main-file identity and
hashes are checked separately from transient WAL and shared memory files.

## Measured regression results

The starting suites passed 16/16 and 39/39 with WAL calibration 4/4.
The six cases on the pinned implementation produced four passes and
two product failures. Both failures return 3. OpenExisting reports the
constructor outcome before any diagnostic API call. A dash means the
interface was not called on the test file.

| Case | OpenExisting | load | loadPending | history | save | Result |
| --- | --- | --- | --- | --- | --- | --- |
| newer_schema | Rejected | — | — | — | — | PASS |
| unrelated_schema | Opened | — | StorageUnavailable | — | — | GAP |
| truncated_json | Opened | StorageUnavailable | StorageUnavailable | StorageUnavailable | StorageUnavailable | PASS |
| oversized_json | Opened | Conflict | Conflict | Conflict | Conflict | PASS |
| id_mismatch | Opened | Conflict | Conflict | Returned both records, wrong ID at v2 | Conflict | GAP |
| unknown_enum | Opened | StorageUnavailable | StorageUnavailable | StorageUnavailable | StorageUnavailable | PASS |

All trials preserved the main file, schema, typed data and original event
hashes. Each W22 save used one write transaction, rolled back with zero
row changes and produced no receipt or version 3. Each direct codec result
matched the table above. For oversized_json the repository refused the
SQLite column length at line 68 before decoding. SQLite structural checks
passed for all four deliberately inconsistent histories.

### Reproduce the W04 failure

1. Use the external build above. Run `& $exe --case unrelated_schema`.
2. Check the successful control and the independent sentinel snapshot.
   With no Incident tables, OpenExisting must reject at construction.
3. Observe `opened=1` followed by a diagnostic loadPending failure
   (StorageUnavailable, SQLite 1). Check equal pre/post hashes and exit 3.
   In the kit's `rs18/RiviveShieldWorkspace/IncidentRuntime/SqliteIncidentRepository.cpp`,
   lines 249–253 check pragmas and foreign keys without checking for
   Incident tables. The later query at line 269 needs incidents.

### Reproduce the W22 failure

1. Run `& $exe --case id_mismatch` against the same build. Confirm both
   healthy controls reach version 3 and the alternate ID decodes.
2. Compare the relational ID with the two records on history(0,10).
   The page must be refused. Instead, version 2 identifies sample-incident-2
   while the SQL key and version 1 identify sample-incident-1.
3. Confirm load, loadPending and the isolated save reject with Conflict.
   The event digest still describes the original version 2. Check zero
   writes, preserved bytes and exit 3. In the same source, lines 279–283
   select and decode only the stored JSON. The ID check at line 125 in
   readRecord applies to the other read paths and the save at line 309.

## Limits

Only synthetic databases under the per-run TEMP directory are used.
These results concern the pinned Windows build and inputs. They do not
establish a migration policy, general durability, a macOS result or closure
of item 12.
