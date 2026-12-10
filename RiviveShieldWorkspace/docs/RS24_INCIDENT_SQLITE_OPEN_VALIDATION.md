# RS-24 Incident SQLite open validation — isolated test component

**Status: test-only implementation.** This does not approve `RS24_INCIDENT_SCHEMA_V1_REVIEW.sql` as a production schema. The available P3 header identifies itself as a review candidate (`docs/design-proposals/Rivive_Shield_UML_Proposal_P3/contracts/p3_draft.hpp:2-3`); its `IncidentRecord` declarations are at lines 580-588. The SQLite schema remains a review proposal, not a production contract.

## Component boundary

`IncidentSqliteOpenValidation` is built as `rs24_incident_sqlite_open_validation` and links the existing `rivive_sqlite` target. It does not vendor, fetch, or build another SQLite library.

- `OpenExisting` uses SQLite `READWRITE` without `CREATE`, requires an existing regular file, configures connection-local `foreign_keys=ON` and `synchronous=FULL`, and validates the expected `user_version`, version-marker row, exact schema-object definitions, WAL mode, `quick_check`, and `foreign_key_check` before returning a connection. Any mismatch fails closed; the validation path performs no application writes.
- The schema identity is an explicit `TestOnlySchemaIdentity` generated from the review SQL in an in-memory database. Its API and namespace are test-only so this unapproved schema cannot silently become a production identity rule. The review SQL itself retains its transaction markers; the test initializer safely delegates those markers to its transaction owner rather than allowing an early script COMMIT.
- `InitializeNewForTesting` exclusively creates a new file (`CREATE_NEW` on Windows, `O_EXCL` on POSIX). It configures and verifies `foreign_keys=ON`, `synchronous=FULL`, and `journal_mode=WAL` before the initialization transaction. The review script's `BEGIN IMMEDIATE` and `COMMIT` statements are parsed as transaction markers: the initializer opens one transaction, executes persistent DDL and `user_version=1`, runs the complete final schema/version/integrity validation, then performs the sole COMMIT. It rolls back any pre-commit failure through RAII. Existing files are refused rather than initialized, overwritten, recovered, or migrated.
- `journal_mode` is configured before BEGIN because changing journal mode is not rolled back with schema changes. The independent WAL test confirms WAL remains selected after a failed transaction while all project schema objects and the new `user_version` are rolled back.
- SQLite connections and prepared statements are RAII-managed. Regression cases force failure after the first persistent schema change and separately during final validation after all schema/version writes but before COMMIT; each reopens its own temporary database and verifies no partial schema or version survives.

## Isolated CTest coverage

Each CTest invocation creates and removes its own unique temporary directory and synthetic database/file. Tests cover new initialization/open/reopen, absent path non-creation, non-SQLite byte preservation, unsupported-version preservation (including refusal by the test initializer), unexpected-schema preservation, corrupt SQLite byte preservation, rollback after the first DDL change, rollback after final validation fails before COMMIT, and WAL persistence independent of rollback.

On Windows, two additional process-level cases use unique named Events rather than timing guesses. The child worker runs the existing test-only initializer and signals only after schema creation, `user_version=1`, and final validation, while still inside the open transaction. Before signaling, the crash-test path explicitly flushes the uncommitted page cache to WAL; the recovery verifier separately requires a nonempty WAL frame area (more than the 32-byte WAL header), then checks `quick_check`, absence of project tables, `user_version=0`, and WAL mode. The crash case confirms the owned worker is still active, terminates it with exit code 98, waits for exit, and verifies that exact exit code before starting the separate recovery process. The comparison case releases the worker to COMMIT and starts a separate verifier that reopens via `OpenExisting` with the same test-only schema identity, then checks the exact single `incident_schema_version` row (`singleton=1`, `version=1`) in addition to the database version and schema. The synchronization callback and optional uncommitted-page flush are test-only hooks; no production Incident repository behavior is added. Both CTest cases have bounded process waits and each creates its own temporary database.

These tests do not implement or validate `SqliteIncidentRepository`, Incident record persistence/history snapshots, `claimDispatch`, identifier or timestamp derivation, migration, disk-capacity reservation, restart reconciliation beyond this isolated initializer crash boundary, or W26. The expected schema identity and all new-database initialization remain explicitly test-only until schema and file-identity contracts are approved.

## Verified Windows x64 results

On Windows 11 x64 with Visual Studio 2026 MSVC 19.52.37029.0, CMake 4.3.1-msvc1, and Ninja 1.13.2, a clean build completed successfully without compiler warnings. The isolated Incident SQLite open-validation selection passed **11/11**; both new process tests passed individually:

- `RS24_incident_sqlite_open_crash_before_commit_recovery` — PASS. The owned worker was abruptly terminated, then `GetExitCodeProcess` returned **98**. The independent verifier confirmed `quick_check=ok`, zero project tables, and `user_version=0`. WAL mode was `wal`; the uncommitted WAL sidecar was present with **222,512 bytes**, including frames flushed before termination.
- `RS24_incident_sqlite_open_commit_survives_reopen` — PASS. The worker committed, and the independent verifier reopened through `OpenExisting` with the explicit test-only identity. It confirmed `quick_check=ok`, project tables present, `user_version=1`, and exactly one version marker row with `singleton=1`, `version=1`. WAL mode remained `wal`; no WAL sidecar remained after reopen.

The full CTest suite passed **36/36**, including Booking and Codec tests. **0 failures; 0 tests not run**. `git diff --check` passed.

## Windows x64 commands

Run from `C:\dev\RS24IncidentSqliteCrashRecovery\RiviveShieldWorkspace` in a Visual Studio Developer Command Prompt (or call `vcvars64.bat` first). These commands use Visual Studio-bundled CMake/Ninja and the existing vcpkg checkout; SQLite is the repository's existing `rivive_sqlite` target.

```bat
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
"C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" -S . -B out/build/incident-crash-recovery-clean3 -G Ninja -DCMAKE_MAKE_PROGRAM="C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe" -DCMAKE_TOOLCHAIN_FILE=C:\dev\vcpkg\scripts\buildsystems\vcpkg.cmake -DVCPKG_TARGET_TRIPLET=x64-windows -DVCPKG_INSTALLED_DIR=C:\dev\RS24IncidentSqliteOpenValidation\RiviveShieldWorkspace\out\vcpkg_installed -DCMAKE_C_COMPILER="C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.37025\bin\Hostx64\x64\cl.exe" -DCMAKE_CXX_COMPILER="C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.37025\bin\Hostx64\x64\cl.exe" -DBUILD_TESTING=ON
"C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build out/build/incident-crash-recovery-clean3 --clean-first --parallel 8
"C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe" --test-dir out/build/incident-crash-recovery-clean3 -R "^RS24_incident_sqlite_open_(crash_before_commit_recovery|commit_survives_reopen)$" --output-on-failure -V
"C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe" --test-dir out/build/incident-crash-recovery-clean3 -R "^RS24_incident_sqlite_open_" --output-on-failure
"C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe" --test-dir out/build/incident-crash-recovery-clean3 --output-on-failure
```
