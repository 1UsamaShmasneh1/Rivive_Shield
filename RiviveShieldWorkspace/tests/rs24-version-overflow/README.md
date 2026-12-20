# RS-24 W15 — Incident record-version overflow

This isolated regression test exercises the real `SqliteIncidentRepository::save` implementation against the SQLite source already pinned in the RS-24 checkout. It is not part of the ordinary project build: the W15 review kit is outside Git and its `Run-Checks.cmake` adds this test directory only for `MODE=VERIFY`.

## Fixed inputs and environment

- Git baseline: `test/rs24-incident-concurrent-save-receipt` at `718129f9552605929bf31fbeabb3d6987dfd1ff8`.
- RS-18 review source: local kit copy pinned to `4400e5326a83e3b66b9b7ded855a45afcfd210ca`.
- W15 kit archive SHA-256: `B05AE06A552964E39452DF6BFE0A68A609D24C60A1535D89081714832207421A`.
- Validated Windows x64 toolchain: MSVC 19.52.37029.0, CMake/CTest 4.3.1-msvc1, and Ninja 1.13.2; C++17 is required.
- Pinned checkout SQLite: 3.54.1. The isolated target links the kit-provided `rs24_review_store`; it does not rebuild that library or bring another SQLite implementation.

## Synthetic boundary setup and evidence limits

The test derives `M` from `std::numeric_limits<sqlite3_int64>::max()` and `U` from `std::numeric_limits<Version>::max()`. It converts `M` to the unsigned `Version` type before calculating `M+1`; it does not calculate `U+1`, use floating point, or bind a value above `M` to SQLite.

Each case creates a unique temporary directory and a new database. The repository initializes the schema using `SqliteOpenMode::InitializeNew`. After closing it, one setup transaction inserts a canonical synthetic `Detected` record at the selected starting record version. The setup binds only SQLite-representable versions and creates matching `incidents`, `evidence`, `accepted_events`, and `record_history` rows. The event hash is produced with the same SHA-256 record commitment as the repository, and evidence metadata is obtained from the canonical JSON representation. Foreign keys remain enabled. This direct SQL is confined to that initial fixture; the record-version advances under test use the repository's real `save` method.

The fixture at `M-1` is deliberately synthetic. It does not claim to contain the intervening record-history snapshots. Each fixture is reopened through `OpenExisting` and validated with repository `load` and `history`, plus a separate read-only SQLite connection that checks `typeof(record_version)` and the exact `sqlite3_column_int64` value. After each save attempt, all handles are closed before reopening and verifying persisted state. Rejected saves are compared against a full logical snapshot of user schema and table values/types, including the relevant incident, history, accepted-event, evidence, and dispatch-claim data.

## Cases

| CTest name | `--case` | Expected evidence |
|---|---|---|
| `RS24_W15_max_valid` | `max_valid` | A real receipt for `M`, followed by exact reopened load/history and SQL verification. |
| `RS24_W15_reject_increment` | `reject_increment` | One valid append attempt for `M+1` returns `Conflict` with `SQLite integer overflow`; reopening proves the evidence insert and every other write rolled back. |
| `RS24_W15_reject_wrapped_zero` | `reject_wrapped_zero` | A valid-shaped request explicitly supplies `expectedRecordVersion=U` and `recordVersion=0`; it returns `Conflict` with `Bad record identity or version` and leaves disk unchanged. This does not claim SQLite stored `U` or that `U+1` was computed. |

Every successful invocation reports the actual receipt/error and reopened verification details, cleans only its own temporary directory, and ends with exactly one marker of the form:

```text
RS24_W15_PASS case=<short_name> run=<unique_id> reopened=1
```

The run ID is newly generated for every process invocation. Assertions are active in Release builds and any unexpected outcome returns a non-zero process status. Failures preserve the case's temporary directory and report its path for diagnosis.

## Running

The official review-kit driver performs the isolated Release configure/build, registers the RS-18, W14/W21 and W15 cases, runs the six-test suite, then repeats the three W15 tests ten sequential times each:

```powershell
cmake "-DREPO=<absolute-checkout-path>" "-DWORK=<new-absolute-work-path-outside-checkout-and-kit>" -DMODE=VERIFY -P "<absolute-kit-path>\Run-Checks.cmake"
```

For a focused diagnostic after that driver has configured the build:

```powershell
ctest --test-dir "<work-path>\VERIFY\build" -C Release -R '^RS24_W15_reject_increment$' -V --no-tests=error
```

The standard application build does not automatically discover this external review-kit test directory. Keep the kit, build output, temporary databases, logs, and reports outside Git; only this task directory is in scope for the W15 source change.
